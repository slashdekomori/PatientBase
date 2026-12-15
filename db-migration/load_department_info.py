#!/usr/bin/env python3
"""Загрузить DepartmentInfo.json в базу отделения без psql (только Python 3).

Пример:
  PGPASSWORD='<пароль>' \
    python3 load_department_info.py DepartmentInfo.json -h <сервер> -U pb -d travma

Параметры подключения, не заданные аргументами, берутся из стандартных
переменных PostgreSQL (PGHOST, PGPORT, PGUSER, PGDATABASE, PGPASSWORD, PGSSLMODE).
Если пароль не задан, скрипт спросит его скрыто.
"""

import argparse
import getpass
import json
import os
import sys
from pathlib import Path

try:
    from pgwire import Connection, PgError
except ImportError:
    sys.exit("Не найден pgwire.py — скопируйте папку db-migration целиком.")


DDL = """
CREATE TABLE IF NOT EXISTS department_info (
    id integer PRIMARY KEY CHECK (id = 1),
    content jsonb NOT NULL,
    updated_at timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE IF NOT EXISTS department_info_lock (
    id integer PRIMARY KEY CHECK (id = 1),
    locked_by text NOT NULL,
    locked_at timestamptz NOT NULL DEFAULT now()
);
"""


def dollar_tag(content):
    """Тег dollar-quoting, гарантированно отсутствующий в JSON."""
    number = 1
    while f"$pb_info_{number}$" in content:
        number += 1
    return f"$pb_info_{number}$"


def main():
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--help", action="help", help="показать справку")
    parser.add_argument("json_file", type=Path, help="путь к DepartmentInfo.json")
    parser.add_argument("-h", "--host", default=os.environ.get("PGHOST"))
    parser.add_argument("-p", "--port", default=os.environ.get("PGPORT") or "5432")
    parser.add_argument("-U", "--username", default=os.environ.get("PGUSER") or "pb")
    parser.add_argument("-d", "--dbname", default=os.environ.get("PGDATABASE"))
    parser.add_argument("--password", default=os.environ.get("PGPASSWORD"))
    parser.add_argument(
        "--sslmode",
        choices=("require", "disable"),
        default="disable" if os.environ.get("PGSSLMODE") == "disable" else "require",
    )
    args = parser.parse_args()

    if not args.json_file.is_file():
        parser.error(f"файл не найден: {args.json_file}")
    if not args.host:
        parser.error("не указан сервер (-h/--host или PGHOST)")
    if not args.dbname:
        parser.error("не указана база (-d/--dbname или PGDATABASE)")

    raw = args.json_file.read_text(encoding="utf-8-sig")
    try:
        data = json.loads(raw)
    except json.JSONDecodeError as exc:
        parser.error(f"некорректный JSON: {exc}")
    if not isinstance(data, dict):
        parser.error("ожидался JSON-объект")

    password = args.password
    if not password:
        if not sys.stdin.isatty():
            parser.error("не указан пароль (PGPASSWORD или --password)")
        password = getpass.getpass(f"Пароль пользователя {args.username}: ")

    tag = dollar_tag(raw)
    sql = DDL + f"""
BEGIN;
INSERT INTO department_info (id, content)
VALUES (1, {tag}{raw}{tag}::jsonb)
ON CONFLICT (id) DO UPDATE
SET content = EXCLUDED.content, updated_at = now();
COMMIT;
"""

    try:
        with Connection(
            host=args.host,
            port=args.port,
            dbname=args.dbname,
            user=args.username,
            password=password,
            sslmode=args.sslmode,
        ) as conn:
            conn.execute(sql)
    except (PgError, OSError) as exc:
        print(f"Ошибка: {exc}", file=sys.stderr)
        return 1

    print(f"DepartmentInfo.json загружен в базу '{args.dbname}': {args.json_file}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
