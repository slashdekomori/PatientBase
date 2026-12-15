# Сервер PatientBase в Docker

## Запуск

Нужны Docker Engine 20.10+ и Compose v2.1+. Если `docker compose` не найден:

```bash
sudo dnf install -y docker-compose-plugin     # или пакет вашего дистрибутива
# если пакета нет:
sudo mkdir -p /usr/local/lib/docker/cli-plugins
sudo curl -fL https://github.com/docker/compose/releases/latest/download/docker-compose-linux-x86_64 \
  -o /usr/local/lib/docker/cli-plugins/docker-compose
sudo chmod +x /usr/local/lib/docker/cli-plugins/docker-compose
docker compose version
```

Скрипты запускаются от root или от пользователя в группе `docker`.

```bash
cd server/docker
./setup.sh
```

Скрипт создаст `.env` со случайными паролями, соберет образ, поднимет базу и напечатает `settings.ini` для клиента.
Повторный запуск безопасен. Имя первой базы можно задать заранее:

```bash
PB_DB_NAME=travma ./setup.sh
```

Если `.env` уже есть, `setup.sh` использует его значения как есть и дополняет
только пустые поля и заглушки `change-me` (пароли — случайными). Поэтому можно
заранее скопировать `.env.example` в `.env` и заполнить нужное. При переезде со
старого сервера впишите в `PB_DB_PASS` прежний пароль — тогда клиенты продолжат
работать без правки `settings.ini`.

`PB_DB_NAME` можно оставить пустым: `setup.sh` только поднимет сервер, а базы
добавятся через `./db.sh add <имя>` или `./db.sh import <каталог>`.

## Файлы

```
docker-compose.yml   сервис PostgreSQL: порт, volume, healthcheck
Dockerfile           postgres:16 + init-скрипт + schema.sql
initdb/10-init.sh    первичная настройка: роль pb, pg_hba, сертификат
setup.sh             первый запуск и обновление
db.sh                add / list / check / backup / restore / import / passwords
.env.example         шаблон настроек
```

`initdb/` — официальный механизм postgres-образа: скрипты оттуда выполняются
один раз, когда volume с данными еще пуст.

## Настройки (.env)

| Переменная | По умолчанию | Назначение |
|---|---|---|
| `PB_DB_NAME` | `travma` | база первого отделения |
| `PB_DB_USER` | `pb` | роль, с которой работает клиент |
| `PB_DB_PASS` | случайный | пароль роли, он же в `settings.ini` |
| `PB_ADMIN_PASS` | случайный | пароль `postgres` (только администрирование) |
| `PB_PORT` | `5432` | порт на сервере |
| `PB_BIND_ADDR` | `0.0.0.0` | адрес, на котором слушать |
| `TZ` | `Europe/Moscow` | часовой пояс |

`.env` — единственный источник настроек. Не задавайте те же переменные в шелле:
Compose отдаст приоритет переменной окружения.

## Клиент

```ini
[database]
host=<IP-сервера>
port=5432
name=travma
user=pb
password=<PB_DB_PASS из .env>
```

Клиент Qt (QPSQL) использует `sslmode=prefer` и подхватывает SSL сам; без SSL
сервер соединение не принимает.

## Отделения

Сервер и учетка общие, база у каждого отделения своя.

```bash
./db.sh list
./db.sh add hirurgia
./db.sh add hirurgia --from travma   # копия базы вместе с данными
./db.sh check hirurgia
```

`add` печатает готовый `settings.ini`. На клиенте нового отделения меняется
только `name`.

## Бэкапы

```bash
./db.sh backup
PB_BACKUP_DIR=/mnt/backup PB_BACKUP_KEEP_DAYS=14 ./db.sh backup
```

Дампы `pg_dump -Fc` и роли кладутся в `./backups`, старое удаляется через 30
дней. Ежедневный запуск через cron:

```
30 2 * * * root cd /opt/patientbase/server/docker && ./db.sh backup >> /var/log/pb-backup.log 2>&1
```

Каталог с дампами нужно уносить с сервера.

## Восстановление и переезд

```bash
./db.sh restore travma travma.dump            # база не должна существовать
./db.sh restore travma travma.dump --force    # перезаписать существующую
./db.sh import /path/to/dumps                 # все базы из каталога, свежий дамп на базу
```

### Переезд на той же машине (одна команда)

Если системный PostgreSQL и Docker на одном сервере и клиенты ходят на
`<IP>:5432`, всё делает `migrate-from-legacy.sh`: проверяет пароль из `.env` на
старом сервере, снимает счетчики и дампы, собирает образ, останавливает старую
службу, поднимает контейнер, импортирует дампы, сверяет счетчики. Старые данные
не удаляются.

```bash
sudo ./migrate-from-legacy.sh          # переезд
sudo ./migrate-from-legacy.sh rollback # вернуть системный PostgreSQL
```

Требования к `.env`: `PB_DB_PASS` — старый пароль роли `pb`, `PB_PORT=5432`,
`PB_BIND_ADDR=0.0.0.0` (или IP сервера). Старая служба по умолчанию
`postgresql`, переопределяется `PB_OLD_SERVICE=postgresql-16`.

Переезд с legacy-сервера (в том числе `server/redos`) на другую машину, без
простоя старого:

1. На старом сервере узнать версию и список баз, снять дампы:

   ```bash
   sudo -u postgres psql -Atc "show server_version"
   sudo -u postgres psql -Atc "select datname from pg_database where not datistemplate"
   sudo bash /opt/patientbase/server/backup.sh   # дампы в /var/backups/patientbase
   ```

   Подойдет и `pg_dump -Fc <база>`, сделанный на старом сервере. Дампы старой
   мажорной версии PostgreSQL восстанавливаются в 16; обратное — нет, поэтому
   если на старом сервере PostgreSQL 17+, соберите образ на его базе.

2. Взять пароль роли `pb` из `settings.ini` любого клиента (в базе он хранится
   только как хеш). Он понадобится на шаге 3, чтобы клиенты не меняли настройки.

3. На новом сервере заполнить `.env` и запустить. `PB_DB_NAME` можно оставить
   пустым: `import` на шаге 4 сам создаст все базы, пустая база-заглушка не
   нужна.

   ```ini
   PB_DB_NAME=
   PB_DB_PASS=<старый пароль pb>
   ```

   ```bash
   ./setup.sh
   ```

4. Восстановить базы. Если дампы лежат в одном каталоге (например,
   `/var/backups/patientbase`), проще одной командой — она берет свежий дамп
   на каждую базу и перезаписывает существующие:

   ```bash
   ./db.sh import /path/to/dumps
   ```

   По одной: `./db.sh restore travma travma.dump --force`.

5. `restore` и `check` показывают, чем схема базы отличается от `schema.sql`
   (`нет столбцов`, `лишние столбцы`), но восстановление не прерывают: у
   тестовых отделений схема может быть своей. Для рабочих отделений недостающие
   столбцы лучше добавить через `ALTER TABLE database ADD COLUMN ...`. Затем
   сравните число строк в `database` и `case_documents` со старым сервером.

6. Переключить клиентов: в `settings.ini` заменить только `host` (или перевести
   IP/имя на новый сервер). Старый сервер не удалять 1–2 недели — это откат.

`globals-*.sql` при переезде не нужен: роль создается заново с паролем из
`.env`. Копировать каталог `PGDATA` между версиями нельзя — только дамп.

## Смена паролей

Пароли из `.env` применяются один раз, при первичной настройке. Перезапуск
контейнера роли не меняет. После правки `.env`:

```bash
./db.sh passwords
```

и обновите `settings.ini` на клиентах. `PB_DB_USER` после настройки менять
нельзя: роль создается один раз.

## Обслуживание

```bash
docker compose logs -f db
docker compose down            # остановить, данные сохраняются
docker compose up -d --wait    # поднять обратно
docker compose exec db psql -U postgres -d travma
```

`docker compose down -v` удаляет volume вместе с данными.

`schema.sql` запекается в образ: после правки — `docker compose up -d --build`.
Новые столбцы в существующие базы добавляются вручную (`ALTER TABLE`), как и
раньше.

Раз в месяц обновляйте базовый образ (патчи PostgreSQL в пределах 16.x):

```bash
docker compose build --pull && docker compose up -d --wait
```

Переход на новую мажорную версию (например, 17) — только дампом и
восстановлением: образ `postgres:16` данные другой мажорной версии не примет.

## Безопасность

Порт нельзя выставлять в интернет: пускает с любого адреса, защита — только SSL
и пароль. Docker публикует порты в обход `ufw`/`firewalld`, поэтому
ограничивайте доступ сетевым экраном или `PB_BIND_ADDR`.

## Типовые проблемы

- **Контейнер не становится healthy** — `docker compose logs db`.
- **`no pg_hba.conf entry ... no encryption`** — клиент подключился без SSL.
- **`password authentication failed`** — пароль не совпадает с `.env`; после
  смены выполните `./db.sh passwords`.
- **`column ... does not exist`** — схема базы отстала от `schema.sql`. `db.sh
  check` перечисляет недостающие столбцы как примечание; добавьте их через
  `ALTER TABLE` и повторите `./db.sh check <база>`.
