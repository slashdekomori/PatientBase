# Дополнительно

## Параметры migrate.py

```bash
python3 migrate.py DataBase.db --settings settings.ini
python3 migrate.py DataBase.db DataBase2.db hirurgia.db --settings settings.ini
python3 migrate.py DataBase.db --host 10.148.170.66 --port 5432 --dbname travma
python3 migrate.py DataBase.db --append                   # добавить к существующим (новые id)
python3 migrate.py DataBase.db --replace                  # заменить существующие случаи
python3 migrate.py DataBase.db --department-info Sources_files/DepartmentInfo.json
python3 migrate.py DataBase.db --sslmode disable          # только для сервера без SSL
python3 migrate.py DataBase.db --yes                      # без вопросов
```

Несколько файлов можно передать списком или положить все `*.db` в папку (тогда
`python3 migrate.py` возьмёт их все). Первый файл в пустую базу сохраняет свои
id, каждый следующий получает id после максимального в базе; дубликаты
пациентов не удаляются.

Если в базе уже есть случаи, скрипт спросит, добавить ли новые. С `--append`
добавляет без вопроса, с `--replace` заменяет все существующие. Импорт и
замена идут одной транзакцией.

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
