# Подключение s3fs и goofys к локальному MinIO

Установите клиенты из официальных репозиториев для своей версии Ubuntu. Сохраните версии:
```bash
s3fs --version
goofys --version
```

Подготовьте каталоги:
```bash
mkdir -p ~/os_lab/mnt/s3fs ~/os_lab/mnt/goofys
printf 'minioadmin:%s\n' "$MINIO_ROOT_PASSWORD" > ~/.passwd-s3fs
chmod 600 ~/.passwd-s3fs
```

s3fs:
```bash
s3fs lab-bucket ~/os_lab/mnt/s3fs \
  -o passwd_file=$HOME/.passwd-s3fs \
  -o url=http://127.0.0.1:9000 \
  -o use_path_request_style \
  -o allow_other
```

goofys (установите бинарный файл отдельно и проверьте `goofys --help` для параметров вашей версии):
```bash
export AWS_ACCESS_KEY_ID=minioadmin
export AWS_SECRET_ACCESS_KEY="$MINIO_ROOT_PASSWORD"
goofys --endpoint http://127.0.0.1:9000 lab-bucket ~/os_lab/mnt/goofys
```

Если версия goofys не принимает endpoint MinIO или требует иных флагов, зафиксируйте версию и ошибку в отчёте; не объявляйте инструмент протестированным. Размонтирование:
```bash
fusermount3 -u ~/os_lab/mnt/s3fs
fusermount3 -u ~/os_lab/mnt/goofys
```
