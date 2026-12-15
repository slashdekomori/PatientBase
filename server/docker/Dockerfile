# PatientBase: PostgreSQL в контейнере.
#
# База — официальный postgres:16 (там уже есть en_US.utf8 и openssl). Сверху
# только init-скрипт и схема. Контекст сборки — каталог server/ (см.
# docker-compose.yml), поэтому schema.sql всегда внутри образа и ничего не
# зависит от путей и SELinux-меток на хосте.
FROM postgres:16

COPY docker/initdb/ /docker-entrypoint-initdb.d/
COPY schema.sql /opt/patientbase/schema.sql

RUN chmod 0755 /docker-entrypoint-initdb.d/*.sh
