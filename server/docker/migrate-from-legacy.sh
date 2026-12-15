#!/usr/bin/env bash
# Одноразовый переезд: системный PostgreSQL -> Docker на той же машине.
#
#   sudo ./migrate-from-legacy.sh            # бэкап, стоп, запуск, импорт, сверка
#   sudo ./migrate-from-legacy.sh --force    # то же, если переезд уже был выполнен
#   sudo ./migrate-from-legacy.sh rollback   # вернуть системный PostgreSQL
#
# Требования:
#   - заполненный .env в этом каталоге, PB_DB_PASS = старый пароль роли pb;
#   - PB_PORT=5432 и PB_BIND_ADDR=0.0.0.0 (клиенты ходят на этот адрес/порт);
#   - рядом лежит legacy-скрипт ../backup.sh (server/backup.sh).
#
# Старые данные не удаляются: служба только останавливается и отключается,
# /var/lib/pgsql и дампы остаются на месте.
#
# Переменные для переопределения:
#   PB_OLD_SERVICE=postgresql-16   имя systemd-службы старого сервера
#   PB_LEGACY_BACKUP_DIR=/var/backups/patientbase   каталог дампов
#   PB_MIGRATION_DIR=/root/pb-migration             куда писать счетчики
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"

DUMPS="${PB_LEGACY_BACKUP_DIR:-/var/backups/patientbase}"
OLD_SERVICE="${PB_OLD_SERVICE:-postgresql}"
WORK="${PB_MIGRATION_DIR:-/root/pb-migration}"
MODE="migrate"
FORCE=0
for arg in "$@"; do
    case "$arg" in
    migrate) MODE="migrate" ;;
    rollback) MODE="rollback" ;;
    --force) FORCE=1 ;;
    *) die "Использование: $0 [migrate|--force|rollback]" ;;
    esac
done

die() { echo "Ошибка: $*" >&2; exit 1; }
say() { printf '\n== %s\n' "$*"; }
gen_pass() { (set +o pipefail; LC_ALL=C tr -dc 'A-Za-z0-9' </dev/urandom | head -c 32); }

get_env() {
    sed -n "s/^[[:space:]]*$1=//p" .env 2>/dev/null | tail -n 1 |
        tr -d '\r' | sed -e 's/^"//' -e 's/"$//' -e "s/^'//" -e "s/'$//"
}

[ "$(id -u)" -eq 0 ] || die "запускать от root: sudo $0"
[ -f .env ] || die "нет .env (см. .env.example)"
command -v docker >/dev/null 2>&1 || die "Docker не установлен"
docker compose version >/dev/null 2>&1 || die "нужен docker compose v2"

# ---------- откат ----------

if [ "$MODE" = "rollback" ]; then
    say "Откат: останавливаю Docker, возвращаю $OLD_SERVICE"
    docker compose down || true
    systemctl enable --now "$OLD_SERVICE"
    rm -f "$WORK/done"
    echo "Готово. Записи, сделанные в Docker после переезда, остались в volume и в старую базу не попали."
    exit 0
fi
[ "$MODE" = "migrate" ] || die "Использование: $0 [migrate|--force|rollback]"
[ "$FORCE" = 1 ] || [ ! -f "$WORK/done" ] ||
    die "Переезд уже выполнялся ($(cat "$WORK/done")). Повторный импорт перезапишет данные,
введенные в Docker после переезда. Если это действительно нужно: sudo $0 --force"
trap 'echo "Сбой. Старые данные не удалены. Откат: sudo $0 rollback" >&2' ERR

# ---------- проверки .env ----------

DB_USER="$(get_env PB_DB_USER)"; DB_USER="${DB_USER:-pb}"
PASS="$(get_env PB_DB_PASS)"
[ -n "$PASS" ] || die "PB_DB_PASS пуст в .env"
case "$PASS" in change-me | ПОМЕНЯТЬ*) die "PB_DB_PASS все еще заглушка" ;; esac

PORT="$(get_env PB_PORT)"; PORT="${PORT:-5432}"
[ "$PORT" = "5432" ] || die "PB_PORT=$PORT, а клиенты ходят на 5432. Исправьте .env."
BIND="$(get_env PB_BIND_ADDR)"; BIND="${BIND:-0.0.0.0}"
case "$BIND" in
127.0.0.1 | ::1) die "PB_BIND_ADDR=$BIND: клиенты с других машин не подключатся. Нужен 0.0.0.0 или IP сервера." ;;
esac

ADMIN="$(get_env PB_ADMIN_PASS)"
case "$ADMIN" in
"" | change-me | ПОМЕНЯТЬ*)
    ADMIN="$(gen_pass)"
    if grep -qE '^[[:space:]]*PB_ADMIN_PASS=' .env; then
        sed -i "s|^[[:space:]]*PB_ADMIN_PASS=.*|PB_ADMIN_PASS=$ADMIN|" .env
    else
        printf 'PB_ADMIN_PASS=%s\n' "$ADMIN" >>.env
    fi
    chmod 600 .env
    echo "Сгенерирован PB_ADMIN_PASS"
    ;;
esac

command -v ss >/dev/null 2>&1 || die "не найден ss"

mkdir -p "$WORK"
chmod 700 "$WORK"

OLD_ACTIVE=0
systemctl is-active --quiet "$OLD_SERVICE" && OLD_ACTIVE=1

if docker volume ls --format '{{.Name}}' | grep -qx patientbase_pgdata; then
    echo "Внимание: volume patientbase_pgdata уже существует — похоже на повторный запуск."
fi

# ---------- снимок старого сервера ----------

DBS=()
if [ "$OLD_ACTIVE" = 1 ]; then
    PSQL="$(command -v psql || true)"
    [ -n "$PSQL" ] || PSQL="$(ls -1 /usr/pgsql-*/bin/psql 2>/dev/null | sort -V | tail -1 || true)"
    [ -n "$PSQL" ] || die "не найден psql (клиент старого PostgreSQL)"

    OLD_VER="$(sudo -u postgres "$PSQL" -Atc 'show server_version_num' | tr -d '[:space:]')"
    [ "$OLD_VER" -lt 170000 ] ||
        die "старый PostgreSQL $OLD_VER; образ postgres:16 не восстановит дамп 17+"

    mapfile -t DBS < <(sudo -u postgres "$PSQL" -Atc \
        "select datname from pg_database where not datistemplate and datname <> 'postgres' order by 1")
    [ ${#DBS[@]} -gt 0 ] || die "на старом сервере нет баз отделений"

    say "Проверяю пароль '$DB_USER' на старом сервере"
    PGPASSWORD="$PASS" "$PSQL" \
        "host=127.0.0.1 port=5432 dbname=${DBS[0]} user=$DB_USER sslmode=require" \
        -tAc 'select 1' >/dev/null ||
        die "PB_DB_PASS не подходит к старому серверу. Возьмите пароль из settings.ini клиента."

    say "Снимаю счетчики"
    : >"$WORK/counts-before.txt"
    for db in "${DBS[@]}"; do
        count="$(sudo -u postgres "$PSQL" -d "$db" -tAc 'select count(*) from database')"
        printf '%s %s\n' "$db" "$count" | tee -a "$WORK/counts-before.txt"
    done

    say "Бэкап legacy в $DUMPS"
    mkdir -p "$DUMPS"
    chmod 700 "$DUMPS"
    PB_BACKUP_DIR="$DUMPS" bash ../backup.sh
else
    echo "Служба '$OLD_SERVICE' уже остановлена — пропускаю проверку пароля, счетчики и бэкап."
    [ -d "$DUMPS" ] || die "нет каталога дампов $DUMPS"
    mapfile -t DBS < <(for f in "$DUMPS"/*.dump; do
        [ -e "$f" ] || continue
        basename "$f" .dump | sed -E 's/-[0-9]{4}-[0-9]{2}-[0-9]{2}_[0-9]{6}$//'
    done | sort -u)
    [ ${#DBS[@]} -gt 0 ] || die "в $DUMPS нет дампов *.dump"
fi

for db in "${DBS[@]}"; do
    compgen -G "$DUMPS/$db-*.dump" >/dev/null || die "нет дампа для базы '$db' в $DUMPS"
done

# ---------- сборка до простоя ----------

say "Собираю образ (старый сервер еще работает)"
docker compose build

# ---------- переключение ----------

if [ "$OLD_ACTIVE" = 1 ]; then
    say "Останавливаю $OLD_SERVICE"
    systemctl stop "$OLD_SERVICE"
    systemctl disable "$OLD_SERVICE" >/dev/null 2>&1 || true
fi

# Контейнер мог остаться от прерванного запуска и держать 5432.
# down удаляет контейнер, но не volume с данными.
docker compose down >/dev/null 2>&1 || true

for _ in $(seq 1 30); do
    ss -ltn | grep -q ':5432 ' || break
    sleep 1
done
ss -ltn | grep -q ':5432 ' && die "порт 5432 все еще занят после остановки $OLD_SERVICE"

say "Поднимаю Docker"
docker compose up -d --wait --wait-timeout 300

say "Синхронизирую пароли ролей с .env"
./db.sh passwords

say "Импортирую дампы из $DUMPS"
./db.sh import "$DUMPS"

# ---------- сверка ----------

if [ -f "$WORK/counts-before.txt" ]; then
    say "Сверяю количество случаев"
    : >"$WORK/counts-after.txt"
    mismatch=0
    for db in "${DBS[@]}"; do
        count="$(docker compose exec -T db psql -U postgres -d "$db" -tAc \
            'select count(*) from database' | tr -d '[:space:]')"
        printf '%s %s\n' "$db" "$count" | tee -a "$WORK/counts-after.txt"
        before="$(awk -v d="$db" '$1 == d { print $2 }' "$WORK/counts-before.txt")"
        if [ -n "$before" ] && [ "$count" != "$before" ]; then
            echo "  ^ было $before" >&2
            mismatch=1
        fi
    done
    [ "$mismatch" = 0 ] && echo "Счетчики совпадают." ||
        echo "ВНИМАНИЕ: счетчики отличаются, см. $WORK/counts-before.txt и counts-after.txt" >&2
fi

CHECK_DB="$(get_env PB_DB_NAME)"
if [ -z "$CHECK_DB" ] || ! printf '%s\n' "${DBS[@]}" | grep -qx "$CHECK_DB"; then
    CHECK_DB="${DBS[0]}"
fi
say "Проверки сервера"
./db.sh list
./db.sh check "$CHECK_DB"

printf 'Миграция %s\n' "$(date '+%F %T')" >"$WORK/done"
chmod 600 "$WORK/done"
systemctl enable docker >/dev/null 2>&1 || true

cat <<EOF

Готово.
  Старые данные: /var/lib/pgsql (не тронуты), служба $OLD_SERVICE отключена.
  Docker включен в автозапуск.
  Откат: sudo $0 rollback

Проверьте на клиенте: открыть случай, сохранить, поиск по фамилии, печать.
Затем:
  - переключите cron с server/backup.sh на ./db.sh backup;
  - копию $DUMPS уберите с сервера;
  - через 1-2 недели удалите старые данные.
EOF
