#!/usr/bin/env python3
"""Перенос старых случаев из SQLite (DataBase.db) в PostgreSQL одной командой.

Не требует psql и pip-пакетов: подключение к PostgreSQL идет по протоколу
самого PostgreSQL из стандартной библиотеки Python 3 (pgwire.py).

Примеры:
    python3 migrate.py DataBase.db
    python3 migrate.py DataBase.db --settings settings.ini
    python3 migrate.py DataBase.db --host 10.0.0.5 --dbname travma --replace
    python3 migrate.py DataBase.db --department-info DepartmentInfo.json

Без аргументов подключения скрипт спросит адрес, базу, пользователя и пароль.
Если рядом с базой или в текущей папке лежит settings.ini, значения host/port/
name/user/password возьмутся оттуда (пароль-заглушка change-me игнорируется).

Что делает:
  * проверяет файл SQLite и считает случаи;
  * подключается к PostgreSQL (SSL, SCRAM/MD5);
  * при необходимости создает таблицы из server/schema.sql (идемпотентно);
  * заменяет/добавляет случаи в таблицу database;
  * переводит даты, время, boolean и числа как старый sqlite_to_csv.py;
  * проверяет количество строк и восстанавливает последовательность id;
  * по желанию загружает DepartmentInfo.json в department_info.
"""

import argparse
import configparser
import datetime
import getpass
import json
import os
import re
import sqlite3
import sys
from pathlib import Path

try:
    from pgwire import Connection, PgError
except ImportError:
    sys.exit("Не найден pgwire.py — скопируйте папку db-migration целиком.")

SCRIPT_DIR = Path(__file__).resolve().parent


class UserError(Exception):
    """Понятная ошибка без стек-трейса."""


# ---------- преобразования значений (как в sqlite_to_csv.py) ----------


def norm_date(v):
    if v is None:
        return None
    m = re.match(r"\s*(\d{4})-(\d{2})-(\d{2})", str(v))
    if not m:
        return None
    try:
        datetime.date(int(m[1]), int(m[2]), int(m[3]))
    except ValueError:
        return None
    return f"{m[1]}-{m[2]}-{m[3]}"


def norm_datetime(v):
    d = norm_date(v)
    if d is None:
        return None
    m = re.match(r"\s*\d{4}-\d{2}-\d{2}[T ](\d{2}):(\d{2})(?::(\d{2}))?", str(v))
    if not m:
        return d + " 00:00:00"
    hh, mm, ss = int(m[1]), int(m[2]), int(m[3] or 0)
    if hh > 23 or mm > 59 or ss > 59:
        return d + " 00:00:00"
    return f"{d} {hh:02d}:{mm:02d}:{ss:02d}"


def norm_bool(v):
    if v is None or v == "":
        return None
    return "true" if str(v).strip().lower() in ("1", "true", "t", "yes") else "false"


def norm_text(v):
    if v is None:
        return None
    if isinstance(v, float):
        return "%.15g" % v
    if isinstance(v, bytes):
        return v.decode("utf-8", "replace")
    return str(v)


def converter_for(sqlite_type):
    t = (sqlite_type or "").upper()
    if t == "DATE":
        return norm_date
    if t == "DATETIME":
        return norm_datetime
    if t == "BOOLEAN":
        return norm_bool
    return norm_text


def csv_field(v):
    """NULL — пустое поле без кавычек, остальное (включая пустую строку) — в кавычках."""
    if v is None:
        return ""
    return '"' + str(v).replace('"', '""') + '"'


def dollar_tag(content):
    number = 1
    while f"$pb_info_{number}$" in content:
        number += 1
    return f"$pb_info_{number}$"


def quote_sqlite(name):
    return '"' + name.replace('"', '""') + '"'


def quote_pg(name):
    if not re.match(r"^[a-z_][a-z0-9_]*$", name):
        raise UserError(f"Недопустимое имя столбца: {name!r}")
    return '"' + name + '"'


# ---------- ввод параметров ----------


def read_settings(path):
    parser = configparser.ConfigParser(interpolation=None)
    try:
        with path.open(encoding="utf-8-sig") as f:
            parser.read_file(f)
    except OSError as exc:
        raise UserError(f"Не удалось прочитать {path}: {exc}") from exc
    except configparser.Error as exc:
        raise UserError(f"Некорректный {path}: {exc}") from exc
    section = None
    for name in parser.sections():
        if name.lower() == "database":
            section = name
            break
    if section is None:
        raise UserError(f"В {path} нет секции [database]")
    keys = ("host", "port", "name", "user", "password")
    return {k: parser.get(section, k, fallback="").strip() for k in keys}


def find_sqlite_file(arg):
    if arg:
        path = Path(arg).expanduser()
        if path.is_file():
            return path
        raise UserError(f"Файл SQLite не найден: {arg}")
    for candidate in sorted(Path.cwd().iterdir()):
        if candidate.is_file() and candidate.name.lower() == "database.db":
            return candidate
    if not sys.stdin.isatty():
        raise UserError("Укажите путь к базе SQLite: python3 migrate.py путь/к/DataBase.db")
    value = input("Путь к базе SQLite (DataBase.db): ").strip()
    if not value:
        raise UserError("Путь к базе SQLite не указан.")
    path = Path(value).expanduser()
    if not path.is_file():
        raise UserError(f"Файл SQLite не найден: {value}")
    return path


def ask(prompt, default=None, secret=False, non_interactive=False):
    if non_interactive:
        if default not in (None, ""):
            return default
        raise UserError(f"Не задано значение: {prompt}. Запустите без --yes или укажите параметр.")
    if not sys.stdin.isatty():
        if default not in (None, ""):
            return default
        raise UserError(f"Не задано значение: {prompt}")
    suffix = f" [{default}]" if default not in (None, "") else ""
    try:
        if secret:
            return getpass.getpass(prompt + suffix + ": ")
        value = input(prompt + suffix + ": ").strip()
    except EOFError as exc:
        raise UserError("Ввод прерван.") from exc
    return value if value else (default or "")


def connection_settings(args, sqlite_path):
    settings = {}
    settings_path = args.settings
    if settings_path is not None:
        settings_path = settings_path.expanduser()
        if not settings_path.is_file():
            raise UserError(f"Файл настроек не найден: {settings_path}")
    else:
        for candidate in (Path.cwd() / "settings.ini", sqlite_path.parent / "settings.ini"):
            if candidate.is_file():
                settings_path = candidate
                break
    if settings_path is not None:
        settings = read_settings(settings_path)
        print(f"Параметры подключения: {settings_path}")

    host = args.host or settings.get("host") or os.environ.get("PGHOST", "")
    port = args.port or settings.get("port") or os.environ.get("PGPORT", "")
    dbname = args.dbname or settings.get("name") or os.environ.get("PGDATABASE", "")
    user = args.user or settings.get("user") or os.environ.get("PGUSER", "") or "pb"
    password = args.password or os.environ.get("PGPASSWORD", "")
    if not password:
        candidate = settings.get("password", "")
        if candidate and candidate not in ("change-me",) and not candidate.startswith("ПОМЕНЯТЬ"):
            password = candidate

    if not host:
        host = ask("Адрес сервера PostgreSQL", default="localhost", non_interactive=args.yes)
    if not port:
        port = ask("Порт PostgreSQL", default="5432", non_interactive=args.yes)
    if not dbname:
        dbname = ask("Имя базы отделения (например, travma)", non_interactive=args.yes)
    if not user:
        user = ask("Пользователь PostgreSQL", default="pb", non_interactive=args.yes)
    if not password:
        password = ask(
            f"Пароль пользователя {user}",
            secret=True,
            non_interactive=args.yes,
        )
    if not password:
        raise UserError("Пароль не задан.")

    try:
        port_num = int(port)
    except ValueError as exc:
        raise UserError(f"Некорректный порт: {port}") from exc
    if not (1 <= port_num <= 65535):
        raise UserError(f"Некорректный порт: {port}")
    return host, port_num, dbname, user, password


# ---------- схема ----------


def find_schema_file(args):
    if args.schema is not None:
        path = args.schema.expanduser()
        if not path.is_file():
            raise UserError(f"Файл схемы не найден: {path}")
        return path
    for candidate in (
        SCRIPT_DIR.parent / "server" / "schema.sql",
        SCRIPT_DIR / "schema.sql",
    ):
        if candidate.is_file():
            return candidate
    return None


def ensure_schema(conn, args, sqlite_path):
    table_exists = conn.scalar("SELECT to_regclass('public.database') IS NOT NULL") == "t"
    schema_path = None if args.no_schema else find_schema_file(args)
    if schema_path is not None:
        try:
            sql = schema_path.read_text(encoding="utf-8")
        except OSError as exc:
            raise UserError(f"Не удалось прочитать {schema_path}: {exc}") from exc
        conn.execute(sql)
        if not table_exists:
            print(f"Создана схема базы из {schema_path}")
        else:
            print("Недостающие служебные таблицы проверены по schema.sql")
        return

    if not table_exists:
        raise UserError(
            "В базе нет таблицы database. Создайте базу на сервере "
            "(cd server/docker && ./db.sh add <имя>) или укажите --schema путь/к/schema.sql."
        )


def target_columns(conn):
    rows, _ = conn.execute(
        "SELECT column_name, is_nullable, column_default, is_identity "
        "FROM information_schema.columns "
        "WHERE table_schema = 'public' AND table_name = 'database' "
        "ORDER BY ordinal_position"
    )
    if not rows:
        raise UserError("В базе нет таблицы database.")
    return rows


# ---------- миграция ----------


def load_sqlite_info(path):
    try:
        sqlite_conn = sqlite3.connect(str(path))
    except sqlite3.Error as exc:
        raise UserError(f"Не удалось открыть {path}: {exc}") from exc
    try:
        table_row = sqlite_conn.execute(
            "SELECT name FROM sqlite_master WHERE type = 'table' AND lower(name) = 'database' LIMIT 1"
        ).fetchone()
        if not table_row:
            raise UserError(f"В {path} нет таблицы DataBase — это точно старая база PatientBase?")
        table = table_row[0]
        qt = quote_sqlite(table)
        info = sqlite_conn.execute(f"PRAGMA table_info({qt})").fetchall()
        names = [r[1] for r in info]
        types = [(r[2] or "").upper() for r in info]
        if not names:
            raise UserError(f"В таблице {table} нет столбцов.")
        total = sqlite_conn.execute(f"SELECT count(*) FROM {qt}").fetchone()[0]
        return sqlite_conn, table, names, types, total
    except Exception:
        sqlite_conn.close()
        raise


def migrate_cases(sqlite_conn, table, names, types, total, conn, args):
    target = target_columns(conn)
    target_names = [r[0] for r in target]

    source_by_lower = {}
    for name in names:
        source_by_lower.setdefault(name.lower(), name)

    common = [name for name in target_names if name in source_by_lower]
    if not common:
        raise UserError("У таблиц database в SQLite и PostgreSQL нет общих столбцов.")
    if "id" not in common and any(r[0] == "id" for r in target):
        print("Примечание: в SQLite нет столбца id — PostgreSQL назначит номера сам.")

    skipped = [name for name in names if name.lower() not in set(target_names)]
    if skipped:
        shown = ", ".join(skipped[:10]) + (" ..." if len(skipped) > 10 else "")
        print(f"Примечание: пропускаю {len(skipped)} столбцов, которых нет в новой базе: {shown}")
    missing = [r[0] for r in target if r[0] not in set(common)]
    if missing:
        print(f"Примечание: {len(missing)} столбцов новой базы отсутствуют в SQLite — останутся пустыми.")

    required = [
        r[0]
        for r in target
        if r[0] in target_names
        and r[1] == "NO"
        and r[2] is None
        and r[3] != "YES"
        and r[0] not in set(common)
    ]
    if required:
        raise UserError(
            "В SQLite не хватает обязательных столбцов новой базы: " + ", ".join(required)
        )

    existing = int(conn.scalar("SELECT count(*) FROM database") or 0)
    replace = args.replace
    if existing > 0 and not replace:
        if not args.yes and sys.stdin.isatty():
            answer = input(
                f"В базе уже {existing} случаев. Заменить их данными из SQLite? [y/N]: "
            ).strip().lower()
            if answer in ("y", "yes", "д", "да"):
                replace = True
            else:
                raise UserError("Отменено: данные в базе не изменены.")
        else:
            raise UserError(
                f"В базе уже {existing} случаев. Запустите с --replace, чтобы заменить их."
            )

    type_by_lower = {name.lower(): types[i] for i, name in enumerate(names)}
    source_name = {name.lower(): source_by_lower[name] for name in common}
    select_cols = ", ".join(quote_sqlite(source_name[name]) for name in common)
    order_col = source_by_lower.get("id")
    order_sql = f" ORDER BY {quote_sqlite(order_col)}" if order_col else " ORDER BY rowid"
    select_sql = f"SELECT {select_cols} FROM {quote_sqlite(table)}{order_sql}"
    converters = [converter_for(type_by_lower[name]) for name in common]
    header = ",".join(quote_pg(name) for name in common) + "\n"
    copy_sql = (
        f"COPY database ({', '.join(quote_pg(n) for n in common)}) "
        "FROM STDIN WITH (FORMAT csv, HEADER true, ENCODING 'UTF8')"
    )

    def csv_chunks():
        yield header.encode("utf-8")
        cursor = sqlite_conn.execute(select_sql)
        buffer = []
        size = 0
        for row in cursor:
            values = [conv(v) for conv, v in zip(converters, row)]
            line = ",".join(csv_field(v) for v in values) + "\n"
            buffer.append(line)
            size += len(line)
            if size >= 65536:
                yield "".join(buffer).encode("utf-8")
                buffer = []
                size = 0
        if buffer:
            yield "".join(buffer).encode("utf-8")

    conn.execute("BEGIN")
    try:
        if existing > 0:
            conn.execute("DELETE FROM database")
        conn.copy_csv(copy_sql, csv_chunks())
        after = int(conn.scalar("SELECT count(*) FROM database") or 0)
        if after != total:
            raise UserError(
                f"После импорта в базе {after} случаев, а в SQLite {total}. Изменения отменены."
            )
        conn.execute(
            "SELECT setval(pg_get_serial_sequence('database', 'id'), "
            "COALESCE(MAX(id), 1), MAX(id) IS NOT NULL) FROM database"
        )
        if args.department_info is not None:
            upsert_department_info(conn, args.department_info)
        conn.execute("COMMIT")
    except Exception:
        try:
            conn.execute("ROLLBACK")
        except Exception:
            pass
        raise

    print(f"Перенесено случаев: {total}")
    if replace and existing > 0:
        print(f"Старые случаи в базе заменены (было {existing}).")


def upsert_department_info(conn, path):
    path = path.expanduser()
    if not path.is_file():
        raise UserError(f"Файл DepartmentInfo.json не найден: {path}")
    try:
        raw = path.read_text(encoding="utf-8-sig")
        data = json.loads(raw)
    except (OSError, json.JSONDecodeError) as exc:
        raise UserError(f"Не удалось прочитать {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise UserError("DepartmentInfo.json должен содержать JSON-объект.")

    has_table = conn.scalar("SELECT to_regclass('public.department_info') IS NOT NULL") == "t"
    if not has_table:
        ddl = SCRIPT_DIR / "department_info.sql"
        if not ddl.is_file():
            raise UserError(
                "В базе нет таблицы department_info (нужен schema.sql или department_info.sql)."
            )
        conn.execute(ddl.read_text(encoding="utf-8"))

    tag = dollar_tag(raw)
    conn.execute(
        f"INSERT INTO department_info (id, content) VALUES (1, {tag}{raw}{tag}::jsonb) "
        "ON CONFLICT (id) DO UPDATE SET content = EXCLUDED.content, updated_at = now()"
    )
    print(f"DepartmentInfo.json загружен: {path.name}")


def run(args):
    sqlite_path = find_sqlite_file(args.sqlite_db)
    print(f"База SQLite: {sqlite_path}")

    sqlite_conn, table, names, types, total = load_sqlite_info(sqlite_path)
    try:
        print(f"Найдено случаев: {total}, столбцов: {len(names)}")
        host, port, dbname, user, password = connection_settings(args, sqlite_path)
        ssl_label = "SSL" if args.sslmode != "disable" else "без SSL"
        print(f"Подключаюсь: {host}:{port}/{dbname}, пользователь {user} ({ssl_label})...")
        try:
            conn = Connection(
                host=host,
                port=port,
                dbname=dbname,
                user=user,
                password=password,
                sslmode=args.sslmode,
            )
        except PgError as exc:
            if exc.code == "3D000":
                raise UserError(
                    f"База '{dbname}' не найдена на сервере. Создайте её администратором: "
                    f"cd server/docker && ./db.sh add {dbname}"
                ) from exc
            if exc.code == "28P01":
                raise UserError(
                    f"Неверный пароль для пользователя '{user}'. "
                    "Возьмите password из settings.ini клиента или из PB_DB_PASS в .env."
                ) from exc
            raise
        try:
            version = conn.scalar("SHOW server_version")
            print(f"Подключено: PostgreSQL {version}")
            ensure_schema(conn, args, sqlite_path)
            migrate_cases(sqlite_conn, table, names, types, total, conn, args)
        finally:
            conn.close()
    finally:
        sqlite_conn.close()

    print()
    print("Готово.")
    print(f"  Случаев в базе '{dbname}': {total}")
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        description="Перенос случаев из старой базы SQLite (DataBase.db) в PostgreSQL.",
        epilog=(
            "Примеры:\n"
            "  python3 migrate.py DataBase.db --settings settings.ini\n"
            "  python3 migrate.py DataBase.db --host 10.0.0.5 --dbname travma --replace"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("sqlite_db", nargs="?", help="путь к файлу DataBase.db")
    parser.add_argument(
        "--settings",
        type=Path,
        help="settings.ini клиента (host/port/name/user/password)",
    )
    parser.add_argument("--host", help="адрес сервера PostgreSQL")
    parser.add_argument("--port", help="порт сервера (по умолчанию 5432)")
    parser.add_argument("-d", "--dbname", help="имя базы отделения (например, travma)")
    parser.add_argument("-U", "--user", help="пользователь PostgreSQL (по умолчанию pb)")
    parser.add_argument("--password", help="пароль (лучше не указывать, спросит скрыто)")
    parser.add_argument(
        "--sslmode",
        choices=("require", "disable"),
        default="require",
        help="SSL: require (по умолчанию) или disable",
    )
    parser.add_argument(
        "--replace",
        action="store_true",
        help="заменить уже существующие случаи в базе",
    )
    parser.add_argument("--schema", type=Path, help="путь к schema.sql")
    parser.add_argument(
        "--no-schema",
        action="store_true",
        help="не применять schema.sql (таблица database уже должна быть)",
    )
    parser.add_argument(
        "--department-info",
        type=Path,
        metavar="FILE",
        help="заодно загрузить DepartmentInfo.json в базу отделения",
    )
    parser.add_argument(
        "--yes",
        "-y",
        action="store_true",
        help="без вопросов (значения должны быть заданы параметрами/settings.ini/переменными)",
    )
    return parser


def main():
    args = build_parser().parse_args()
    try:
        return run(args)
    except KeyboardInterrupt:
        print("\nОтменено.", file=sys.stderr)
        return 130
    except UserError as exc:
        print(f"Ошибка: {exc}", file=sys.stderr)
        return 1
    except PgError as exc:
        print(f"Ошибка PostgreSQL: {exc}", file=sys.stderr)
        return 1
    except sqlite3.Error as exc:
        print(f"Ошибка SQLite: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"Ошибка ввода-вывода: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
