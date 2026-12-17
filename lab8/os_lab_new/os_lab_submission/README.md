# Лабораторная работа: FUSE + SQLite, S3 Benchmark и Hybrid Storage

Проект содержит исходный код и воспроизводимые сценарии для трёх частей задания.
**Важно:** результаты benchmark в `results/` намеренно не заполнены вымышленными числами. Их необходимо получить запуском экспериментов на целевой машине.

## 1. Требования

Ubuntu 22.04/24.04 или WSL2 с доступным `/dev/fuse`; FUSE 3; SQLite; GCC; Python 3.10+; Docker Compose для MinIO.

```bash
sudo apt update
sudo apt install -y build-essential pkg-config libfuse3-dev fuse3 \
  sqlite3 libsqlite3-dev python3 python3-venv python3-pip
```

Проверка:
```bash
pkg-config --modversion fuse3
ls -l /dev/fuse
```
Если `/dev/fuse` отсутствует, FUSE mount в данной конфигурации WSL недоступен. Используйте полноценную Ubuntu VM/компьютер с Linux или настройте WSL2 с поддержкой FUSE; не подменяйте проверку демонстрацией обычной папки.

## 2. Задание 1 — FUSE + SQLite

```bash
make
mkdir -p mount
./sqlitefs --db ./data.sqlite mount -f -s
```
Команда запускается в первом терминале. Во втором:
```bash
mkdir mount/docs
printf 'hello FUSE\n' > mount/docs/test.txt
cat mount/docs/test.txt
stat mount/docs/test.txt
printf '!' >> mount/docs/test.txt
cat mount/docs/test.txt
rmdir mount/docs                 # ожидается ENOTEMPTY
rm mount/docs/test.txt
rmdir mount/docs
fusermount3 -u mount
```
Повторно смонтируйте ту же БД и проверьте сохранение файла, который не удаляли перед размонтированием.

Запуск автотестов (FUSE уже смонтирована в `mount`):
```bash
python3 -m pip install -r benchmark/requirements.txt
python3 tests/test_fuse.py --mount ./mount
```

## 3. Задание 2 — MinIO и benchmark

```bash
cd docker
export MINIO_ROOT_PASSWORD='local-only-change-me-123456'
docker compose up -d
cd ..
python3 -m venv .venv
source .venv/bin/activate
pip install -r benchmark/requirements.txt
```

Создайте bucket:
```bash
export AWS_ACCESS_KEY_ID=minioadmin
export AWS_SECRET_ACCESS_KEY="$MINIO_ROOT_PASSWORD"
python3 benchmark/setup_bucket.py
```

Для FUSE-клиентов смонтируйте один и тот же bucket в `mnt/s3fs` и `mnt/goofys` по инструкции `docs/SETUP_S3_CLIENTS.md`. Затем запустите:
```bash
python3 benchmark/run_benchmark.py --endpoint http://127.0.0.1:9000 \
  --bucket lab-bucket --s3fs-mount ./mnt/s3fs --goofys-mount ./mnt/goofys \
  --runs 5 --output results/benchmark.csv
python3 benchmark/plot_results.py --input results/benchmark.csv --outdir results
```
Скрипт проверяет, какие workloads реально поддерживаются. Для B6 Goofys/API могут вернуть `unsupported`; это фиксируется как ограничение, а не как нулевая скорость.

## 4. Задание 3 — Hybrid Storage

Архитектура, допущения, классификация данных, отказоустойчивость, безопасность, capacity и trade-offs описаны в `docs/REPORT.md`; диаграмма — `docs/hybrid_storage.mmd`.

## 5. Компиляция

```bash
make clean && make
```

Если компилятор сообщает об ошибке FUSE API, сохраните полный вывод `make` и версию `pkg-config --modversion fuse3`: API зависит от установленной версии.

## 6. Состав сдачи

- `src/sqlitefs.c` — FUSE-демон;
- `sql/schema.sql` — схема SQLite;
- `tests/test_fuse.py` — функциональные и негативные тесты;
- `benchmark/` — воспроизводимые эксперименты и построение графиков;
- `docker/docker-compose.yml` — локальный MinIO;
- `docs/REPORT.md` — отчётная основа;
- `docs/DEFENSE.md` — ответы на вопросы защиты.

Перед сдачей заполните в отчёте фактические версии, конфигурацию машины и измеренные значения. Не заявляйте, что тесты пройдены, пока они не были запущены.
