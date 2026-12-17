import os
import sys
import boto3

ENDPOINT = os.getenv("S3_ENDPOINT", "http://127.0.0.1:9000")
BUCKET   = os.getenv("S3_BUCKET", "lab-bucket")

ak = os.getenv("AWS_ACCESS_KEY_ID")
sk = os.getenv("AWS_SECRET_ACCESS_KEY")
if not ak or not sk:
    sys.exit("ERROR: set AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY")

s3 = boto3.client(
    "s3",
    endpoint_url=ENDPOINT,
    aws_access_key_id=ak,
    aws_secret_access_key=sk,
    region_name="us-east-1",
)

try:
    s3.create_bucket(Bucket=BUCKET)
    print(f"Created bucket: {BUCKET}")
except s3.exceptions.BucketAlreadyOwnedByYou:
    print(f"Bucket already exists: {BUCKET}")
except Exception as e:
    msg = str(e)
    if "BucketAlreadyOwnedByYou" in msg or "BucketAlreadyExists" in msg:
        print(f"Bucket already exists: {BUCKET}")
    else:
        raise