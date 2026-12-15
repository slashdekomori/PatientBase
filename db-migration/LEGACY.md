# Дополнительно

## Параметры migrate.py

```bash
python3 migrate.py DataBase.db --settings settings.ini
python3 migrate.py DataBase.db --host 10.148.170.66 --port 5432 --dbname travma
python3 migrate.py DataBase.db --replace                  # заменить существующие случаи
python3 migrate.py DataBase.db --department-info Sources_files/DepartmentInfo.json
python3 migrate.py DataBase.db --sslmode disable          # только для сервера без SSL
python3 migrate.py DataBase.db --yes                      # без вопросов
```

Если в базе уже есть случаи, скрипт спросит, заменить ли их; с `--replace`
заменяет без вопроса. Замена и импорт идут одной транзакцией.

## DepartmentInfo.json отдельно

```bash
PGPASSWORD='<пароль>' python3 load_department_info.py DepartmentInfo.json \
    -h 10.148.170.66 -p 5432 -U pb -d travma
```

## Старый способ: CSV + psql

Нужен установленный `psql`:

```bash
python3 sqlite_to_csv.py DataBase.db
PGPASSWORD='<пароль>' PGSSLMODE=require \
    psql -h <IP-сервера> -U pb -d <база-отделения> -f load_cases.sql
```

Служебные таблицы в уже существующей базе вручную:

```bash
PGPASSWORD='<пароль>' PGSSLMODE=require \
    psql -h <IP-сервера> -U pb -d <база-отделения> -f case_documents.sql

PGPASSWORD='<пароль>' PGSSLMODE=require \
    psql -h <IP-сервера> -U pb -d <база-отделения> -f department_info.sql
```

Клиент при каждом запуске сам синхронизирует настройки с сервером: если в базе
пусто, а локальный файл есть — загружает его; если локальный файл правился без
связи с сервером — загружает локальные изменения. Окно настроек записывает
изменения в базу, а при недоступности сервера — только локально.
