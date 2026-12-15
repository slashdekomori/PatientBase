# Перенос базы (SQLite → PostgreSQL)

1. Положите в эту папку `DataBase.db` и `settings.ini` клиента.
2. При необходимости в `settings.ini` поменяйте в  поле `name=` на
   имя отделения (`travma`, `neurohir`, ...) и `host=`, если сервер другой.
3. Запустите:

   ```bash
   python3 migrate.py
   ```

Готово. `psql` и дополнительные пакеты не нужны — только Python 3.

Если базы отделения на сервере ещё нет, администратор создаёт её так:

```bash
cd server/docker && ./db.sh add travma
```

Дополнительные параметры: `python3 migrate.py --help`.
Старый способ через `psql` и CSV: [LEGACY.md](LEGACY.md).
