#!/usr/bin/env bash
# Первый запуск сервера PatientBase в Docker.
#
#   ./setup.sh
#
# Если .env уже есть, берутся значения из него; пустые и заглушки (change-me)
# заполняются: сначала значением из переменной шелла (PB_DB_NAME=travma
# ./setup.sh), иначе случайным паролем или значением по умолчанию. Если .env
# нет, он создается целиком. Дальше: сборка образа, запуск и первая база
# отделения. Повторный запуск безопасен: заполненные значения и данные не
# меняются.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"

die() { echo "Ошибка: $*" >&2; exit 1; }

# 32 символа латиницы и цифр: без спецсимволов, чтобы не ломать .env.
gen_pass() { (set +o pipefail; LC_ALL=C tr -dc 'A-Za-z0-9' </dev/urandom | head -c 32); }

# Значение из .env без выполнения файла и без кавычек.
env_get() {
    [ -f .env ] || return 0
    local line
    line="$(grep -E "^[[:space:]]*$1=" .env | tail -n 1 || true)"
    [ -n "$line" ] || return 0
    printf '%s' "${line#*=}" | tr -d '\r' | sed -e 's/^"//' -e 's/"$//' -e "s/^'//" -e "s/'$//"
}

# Записывает key=value: заменяет существующую строку или добавляет в конец.
env_set() {
    local key="$1" value="$2" tmp
    tmp="$(mktemp ./.env.XXXXXX)"
    awk -v k="$key" -v v="$value" '
        $0 ~ "^[[:space:]]*" k "=" { print k "=" v; seen = 1; next }
        { print }
        END { if (!seen) print k "=" v }
    ' .env >"$tmp"
    mv "$tmp" .env
}

is_placeholder() {
    case "$1" in
    "" | change-me | ПОМЕНЯТЬ*) return 0 ;;
    *) return 1 ;;
    esac
}

require_env() {
    local value
    value="$(env_get "$1")"
    [ -n "$value" ] || die "$1 не задан в .env (см. .env.example)"
    is_placeholder "$value" && die "$1 в .env все еще содержит заглушку"
    printf '%s' "$value"
}

command -v docker >/dev/null 2>&1 || die "Docker не установлен. Инструкция — в README.md"
docker compose version >/dev/null 2>&1 ||
    die "Нужен Docker Compose v2.1+ (команда 'docker compose'). Инструкция — в README.md"

# ---------- .env ----------

CREATED=0
FILLED=0
GENERATED_PASSWORDS=0

if [ ! -f .env ]; then
    umask 077
    printf '# Сгенерировано setup.sh %s. Реальные пароли: не коммитить в git.\n' "$(date +%F)" >.env
    CREATED=1
fi

# Заполняет ключ, если он пуст или оставлен заглушкой.
env_fill() {
    if is_placeholder "$(env_get "$1")"; then
        env_set "$1" "$2"
        FILLED=1
    fi
}

env_fill_pass() {
    local key="$1" from_shell="${!1:-}"
    is_placeholder "$(env_get "$key")" || return 0
    if [ -n "$from_shell" ] && ! is_placeholder "$from_shell"; then
        env_set "$key" "$from_shell"
    else
        env_set "$key" "$(gen_pass)"
        GENERATED_PASSWORDS=1
    fi
    FILLED=1
}

env_fill_pass PB_ADMIN_PASS
env_fill PB_DB_USER "${PB_DB_USER:-pb}"
env_fill_pass PB_DB_PASS

# PB_DB_NAME — только для первой базы при обычной установке. Если ключ уже есть
# в .env (в том числе пустой), не трогаем: пусто = базы создаст ./db.sh import/add.
if [ "$CREATED" = 1 ] || ! grep -qE '^[[:space:]]*PB_DB_NAME=' .env; then
    if is_placeholder "$(env_get PB_DB_NAME)"; then
        DB_NAME="${PB_DB_NAME:-}"
        if [ -z "$DB_NAME" ] && [ -t 0 ]; then
            printf 'Имя базы первого отделения (например, travma) [patientbase]: '
            read -r DB_NAME
        fi
        DB_NAME="${DB_NAME:-patientbase}"
        [[ "$DB_NAME" =~ ^[a-z_][a-z0-9_]{0,62}$ ]] ||
            die "Имя базы '$DB_NAME': строчная латиница, цифры и _ (пример: travma)"
        case "$DB_NAME" in
        postgres | template0 | template1) die "Имя '$DB_NAME' занято системой" ;;
        esac
        env_set PB_DB_NAME "$DB_NAME"
        FILLED=1
    fi
fi

env_fill PB_PORT "${PB_PORT:-5432}"
env_fill PB_BIND_ADDR "${PB_BIND_ADDR:-0.0.0.0}"
env_fill TZ "${TZ:-Europe/Moscow}"
chmod 600 .env 2>/dev/null || true

if [ "$CREATED" = 1 ]; then
    echo "Создан .env со случайными паролями"
elif [ "$FILLED" = 1 ]; then
    echo "Дополнил .env: пустые и заглушки заменены"
else
    echo "Использую существующий .env"
fi

# Пароли применяются ролям только при первичной настройке пустого volume.
if [ "$GENERATED_PASSWORDS" = 1 ] && docker volume ls --format '{{.Name}}' | grep -qx patientbase_pgdata; then
    echo
    echo "Внимание: volume с данными уже существует, роли в нем сохранили прежние"
    echo "пароли. Новые значения из .env примените после запуска: ./db.sh passwords"
fi

# ---------- проверка настроек ----------

require_env PB_ADMIN_PASS >/dev/null # проверка для compose (PB_ADMIN_PASS:?...)
DB_USER="$(require_env PB_DB_USER)"
DB_NAME="$(env_get PB_DB_NAME)"
PORT="$(env_get PB_PORT)"; PORT="${PORT:-5432}"
BIND_ADDR="$(env_get PB_BIND_ADDR)"; BIND_ADDR="${BIND_ADDR:-0.0.0.0}"

if ! is_placeholder "$DB_NAME"; then
    [[ "$DB_NAME" =~ ^[a-z_][a-z0-9_]{0,62}$ ]] ||
        die "PB_DB_NAME в .env: строчная латиница, цифры и _ (пример: travma)"
fi
[[ "$DB_USER" =~ ^[a-z_][a-z0-9_]{0,62}$ ]] || die "PB_DB_USER в .env: строчная латиница, цифры и _"
[ "$DB_USER" != "postgres" ] || die "PB_DB_USER=postgres использовать нельзя"

echo "Собираю образ и запускаю контейнер..."
docker compose up -d --build --wait --wait-timeout 180

# Базы отделений создает только db.sh; setup.sh просто вызывает его.
if is_placeholder "$DB_NAME"; then
    echo "PB_DB_NAME пуст — базы не создаю (добавьте ./db.sh add <имя> или ./db.sh import <каталог>)"
else
    echo "Проверяю базу первого отделения '$DB_NAME'..."
    ./db.sh add --if-not-exists "$DB_NAME"
    ./db.sh check "$DB_NAME"
fi

cat <<EOF

Готово. Сервер слушает ${BIND_ADDR}:${PORT}.
Порт ${PORT} нельзя выставлять в интернет: защита — только пароль и SSL.

Дальше:
  ./db.sh list                 список баз
  ./db.sh add <имя>            еще одно отделение
  ./db.sh import <каталог>     все базы из дампов (свежий на базу)
  ./db.sh backup               бэкап всех баз в ./backups
  ./db.sh passwords            применить пароли после правки .env
EOF
