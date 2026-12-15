#!/usr/bin/env python3
"""Перенос старых случаев из SQLite (DataBase.db) в PostgreSQL одной командой.

Можно перенести одну или несколько старых баз в одну базу PostgreSQL: id
перенумеровываются так, чтобы не было конфликтов; одинаковые пациенты из разных
баз остаются отдельными записями.

Не требует psql и pip-пакетов: подключение к PostgreSQL идет по протоколу
самого PostgreSQL из стандартной библиотеки Python 3 (pgwire.py).

Примеры:
    python3 migrate.py
    python3 migrate.py DataBase.db DataBase2.db --settings settings.ini
    python3 migrate.py DataBase.db --host 10.0.0.5 --dbname travma --replace
    python3 migrate.py DataBase.db --department-info DepartmentInfo.json

Без аргументов подключения скрипт спросит адрес, базу, пользователя и пароль.
Если рядом с базой или в текущей папке лежит settings.ini, значения host/port/
name/user/password возьмутся оттуда (пароль-заглушка change-me игнорируется).

Что делает:
  * проверяет файлы SQLite и считает случаи;
  * подключается к PostgreSQL (SSL, SCRAM/MD5);
  * при необходимости создает таблицы из server/schema.sql (идемпотентно);
  * переносит одну или несколько баз в таблицу database;
  * переводит даты, время, boolean и числа как старый sqlite_to_csv.py;
  * при конфликте id сдвигает id новой базы после максимального id в целевой;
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
DB_SUFFIXES = (".db", ".sqlite", ".sqlite3")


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


def db_files_in_dir(directory):
    return sorted(
        p
        for p in directory.iterdir()
        if p.is_file() and p.suffix.lower() in DB_SUFFIXES
    )


def find_sqlite_files(values):
    if values:
        files = []
        for value in values:
            path = Path(value).expanduser()
            if path.is_dir():
                found = db_files_in_dir(path)
                if not found:
                    raise UserError(f"В папке {path} нет файлов *.db")
                files.extend(found)
            elif path.is_file():
                files.append(path)
            else:
                raise UserError(f"Файл SQLite не найден: {value}")
        return files

    candidates = db_files_in_dir(Path.cwd())
    if candidates:
        return candidates
    if not sys.stdin.isatty():
        raise UserError("Укажите путь к базе SQLite: python3 migrate.py путь/к/DataBase.db")
    value = input("Путь к базе SQLite (можно несколько через запятую): ").strip()
    if not value:
        raise UserError("Путь к базе SQLite не указан.")
    parts = [part.strip() for part in value.split(",") if part.strip()]
    return find_sqlite_files(parts)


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


def ensure_schema(conn, args):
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


def sync_sequence(conn):
    conn.execute(
        "SELECT setval(pg_get_serial_sequence('database', 'id'), "
        "COALESCE(MAX(id), 1), MAX(id) IS NOT NULL) FROM database"
    )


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
        return table, names, types, total
    finally:
        sqlite_conn.close()


def analyze_sources(file_infos, target):
    target_names = [r[0] for r in target]
    target_set = set(target_names)
    sources = []
    for path, table, names, types, total in file_infos:
        source_by_lower = {}
        for name in names:
            source_by_lower.setdefault(name.lower(), name)

        common = [name for name in target_names if name in source_by_lower]
        if not common:
            raise UserError(f"{path.name}: у таблиц database в SQLite и PostgreSQL нет общих столбцов.")

        required = [
            r[0]
            for r in target
            if r[1] == "NO"
            and r[2] is None
            and r[3] != "YES"
            and r[0] not in set(common)
        ]
        if required:
            raise UserError(
                f"{path.name}: в SQLite не хватает обязательных столбцов новой базы: "
                + ", ".join(required)
            )

        skipped = [name for name in names if name.lower() not in target_set]
        if skipped:
            shown = ", ".join(skipped[:10]) + (" ..." if len(skipped) > 10 else "")
            print(
                f"Примечание: в {path.name} пропускаю {len(skipped)} столбцов, "
                f"которых нет в новой базе: {shown}"
            )
        if "id" not in common and "id" in target_set:
            print(f"Примечание: в {path.name} нет столбца id — PostgreSQL назначит номера сам.")

        type_by_lower = {name.lower(): types[i] for i, name in enumerate(names)}
        sources.append(
            {
                "path": path,
                "table": table,
                "names": names,
                "types": types,
                "total": total,
                "common": common,
                "source_name": {name: source_by_lower[name] for name in common},
                "converters": [converter_for(type_by_lower[name]) for name in common],
                "id_pos": common.index("id") if "id" in common else None,
                "has_id": "id" in source_by_lower,
                "order_by": source_by_lower.get("id"),
            }
        )
    return sources


def import_source(conn, source, current_max):
    path = source["path"]
    total = source["total"]
    if total == 0:
        return 0, ""

    table = source["table"]
    common = source["common"]
    qt = quote_sqlite(table)
    id_pos = source["id_pos"]
    offset = None
    id_range_text = ""

    sqlite_conn = sqlite3.connect(str(path))
    try:
        if id_pos is not None:
            qid = quote_sqlite(source["source_name"]["id"])
            row = sqlite_conn.execute(
                f"SELECT MIN({qid}), MAX({qid}), "
                f"SUM(CASE WHEN {qid} IS NULL THEN 1 ELSE 0 END) FROM {qt}"
            ).fetchone()
            min_id, max_id, null_ids = row
            if null_ids:
                raise UserError(f"{path.name}: есть строки без id — перенос невозможен.")
            min_id = int(min_id)
            max_id = int(max_id)
            # Первый файл в пустую базу сохраняет свои id; остальные сдвигаются
            # после максимального id, чтобы не было конфликтов.
            offset = 0 if current_max == 0 else current_max - min_id + 1
            new_min = min_id + offset
            new_max = max_id + offset
            id_range_text = f" (id {min_id}..{max_id} -> {new_min}..{new_max})"

        select_cols = ", ".join(
            quote_sqlite(source["source_name"][name]) for name in common
        )
        order_col = source["order_by"]
        order_sql = f" ORDER BY {quote_sqlite(order_col)}" if order_col else " ORDER BY rowid"
        select_sql = f"SELECT {select_cols} FROM {qt}{order_sql}"
        converters = source["converters"]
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
                values = []
                for idx, (conv, value) in enumerate(zip(converters, row)):
                    if idx == id_pos:
                        try:
                            values.append(str(int(value) + offset))
                        except (TypeError, ValueError) as exc:
                            raise UserError(
                                f"{path.name}: некорректный id {value!r}."
                            ) from exc
                    else:
                        values.append(conv(value))
                line = ",".join(csv_field(v) for v in values) + "\n"
                buffer.append(line)
                size += len(line)
                if size >= 65536:
                    yield "".join(buffer).encode("utf-8")
                    buffer = []
                    size = 0
            if buffer:
                yield "".join(buffer).encode("utf-8")

        if id_pos is None:
            # Без явного id строки получат nextval — последовательность должна
            # быть уже после существующих записей.
            sync_sequence(conn)
        conn.copy_csv(copy_sql, csv_chunks())
    finally:
        sqlite_conn.close()
    return total, id_range_text


def migrate_sources(sources, conn, args):
    existing = int(conn.scalar("SELECT count(*) FROM database") or 0)
    replace = args.replace
    append = args.append

    if existing > 0 and not replace and not append:
        if not args.yes and sys.stdin.isatty():
            answer = input(
                f"В базе уже {existing} случаев. Добавить новые к существующим "
                "(id будут новыми)? [Y/n]: "
            ).strip().lower()
            if answer in ("", "y", "yes", "д", "да"):
                append = True
            else:
                raise UserError(
                    "Отменено: данные в базе не изменены. Для замены запустите с --replace."
                )
        else:
            raise UserError(
                f"В базе уже {existing} случаев. Укажите --append (добавить) "
                "или --replace (заменить)."
            )

    conn.execute("BEGIN")
    try:
        if replace and existing > 0:
            conn.execute("DELETE FROM database")
        current_max = 0
        if not replace:
            current_max = int(conn.scalar("SELECT COALESCE(MAX(id), 0) FROM database") or 0)

        added = 0
        for index, source in enumerate(sources, 1):
            if len(sources) > 1:
                print(f"== [{index}/{len(sources)}] {source['path'].name}")
            loaded, id_range_text = import_source(conn, source, current_max)
            added += loaded
            current_max = int(conn.scalar("SELECT COALESCE(MAX(id), 0) FROM database") or 0)
            if len(sources) > 1:
                print(f"  Перенесено: {loaded}{id_range_text}")
            else:
                print(f"Перенесено случаев: {loaded}{id_range_text}")

        expected = added if replace else existing + added
        after = int(conn.scalar("SELECT count(*) FROM database") or 0)
        if after != expected:
            raise UserError(
                f"После импорта в базе {after} случаев, ожидалось {expected}. Изменения отменены."
            )
        sync_sequence(conn)
        if args.department_info is not None:
            upsert_department_info(conn, args.department_info)
        conn.execute("COMMIT")
    except Exception:
        try:
            conn.execute("ROLLBACK")
        except Exception:
            pass
        raise

    if replace and existing > 0:
        print(f"Старые случаи в базе заменены (было {existing}).")
    return existing, added, after, replace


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
    sqlite_paths = find_sqlite_files(args.sqlite_db)
    file_infos = []
    if len(sqlite_paths) == 1:
        print(f"База SQLite: {sqlite_paths[0]}")
    else:
        print(f"Баз SQLite: {len(sqlite_paths)}")
    for index, path in enumerate(sqlite_paths, 1):
        table, names, types, total = load_sqlite_info(path)
        file_infos.append((path, table, names, types, total))
        if len(sqlite_paths) == 1:
            print(f"Найдено случаев: {total}, столбцов: {len(names)}")
        else:
            print(f"  [{index}/{len(sqlite_paths)}] {path.name}: случаев {total}")

    host, port, dbname, user, password = connection_settings(args, sqlite_paths[0])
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
        ensure_schema(conn, args)
        sources = analyze_sources(file_infos, target_columns(conn))
        existing, added, after, _ = migrate_sources(sources, conn, args)
    finally:
        conn.close()

    print()
    print("Готово.")
    if len(sources) > 1:
        print(f"  Файлов: {len(sources)}")
    print(f"  Добавлено случаев: {added}")
    print(f"  Случаев в базе '{dbname}': {after}")
    return 0


def build_parser():
    parser = argparse.ArgumentParser(
        description="Перенос случаев из старых баз SQLite (DataBase.db) в PostgreSQL.",
        epilog=(
            "Примеры:\n"
            "  python3 migrate.py\n"
            "  python3 migrate.py DataBase.db DataBase2.db --settings settings.ini\n"
            "  python3 migrate.py DataBase.db --host 10.0.0.5 --dbname travma --append\n"
            "  python3 migrate.py DataBase.db --host 10.0.0.5 --dbname travma --replace"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "sqlite_db",
        nargs="*",
        help="файл(ы) DataBase.db или папка с ними (по умолчанию все *.db в текущей папке)",
    )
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
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--append",
        action="store_true",
        help="добавить случаи к существующим (новые id, без замены)",
    )
    mode.add_argument(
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
