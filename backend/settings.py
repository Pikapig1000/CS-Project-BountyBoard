import os
from pathlib import Path
from urllib.parse import urlsplit

from django.core.exceptions import ImproperlyConfigured, ValidationError
from django.core.validators import URLValidator


def secret_setting(name):
    if secret_file := os.getenv(f"{name}_FILE"):
        return Path(secret_file).read_text().strip()
    return os.environ[name]


ROOT = Path(__file__).resolve().parent.parent
LOCAL = os.getenv("BB_LOCAL") == "1"
DEMO_URL = os.getenv("BB_DEMO_URL", "").rstrip("/")
SHARED_DEMO = bool(DEMO_URL)
if SHARED_DEMO:
    try:
        URLValidator(schemes=["https"])(DEMO_URL)
        demo_address = urlsplit(DEMO_URL)
        if (not LOCAL or demo_address.netloc != demo_address.hostname
                or demo_address.path or demo_address.query or demo_address.fragment):
            raise ValueError
    except (ValidationError, ValueError):
        raise ImproperlyConfigured(
            "BB_DEMO_URL requires BB_LOCAL=1 and an HTTPS hostname without a path or port."
        ) from None
SECRET_KEY = secret_setting("BB_SECRET_KEY")
ALLOWED_HOSTS = os.getenv("BB_ALLOWED_HOSTS", "localhost,127.0.0.1").split(",")
if SHARED_DEMO:
    ALLOWED_HOSTS.append(demo_address.hostname)
CSRF_TRUSTED_ORIGINS = [DEMO_URL] if SHARED_DEMO else []
ROOT_URLCONF = "backend.urls"
DEFAULT_AUTO_FIELD = "django.db.models.BigAutoField"
INSTALLED_APPS = ["django.contrib.contenttypes", "django.contrib.auth", "django.contrib.sessions", "backend"]
MIDDLEWARE = [
    "django.middleware.security.SecurityMiddleware",
    "django.middleware.common.CommonMiddleware",
    "backend.middleware.response_headers",
    "django.contrib.sessions.middleware.SessionMiddleware",
    "django.middleware.csrf.CsrfViewMiddleware",
    "django.middleware.clickjacking.XFrameOptionsMiddleware",
    "django.contrib.auth.middleware.AuthenticationMiddleware",
]
AUTH_USER_MODEL = "backend.User"
PASSWORD_HASHERS = ["django.contrib.auth.hashers.Argon2PasswordHasher"]
AUTH_PASSWORD_VALIDATORS = [
    {"NAME": "django.contrib.auth.password_validation.UserAttributeSimilarityValidator"},
    {"NAME": "django.contrib.auth.password_validation.MinimumLengthValidator", "OPTIONS": {"min_length": 15}},
    {"NAME": "django.contrib.auth.password_validation.CommonPasswordValidator"},
    {"NAME": "django.contrib.auth.password_validation.NumericPasswordValidator"},
]
DATABASES = {
    "default": {
        "ENGINE": "django.db.backends.mysql",
        "NAME": os.getenv("BB_DB_NAME", "bountyboard"),
        "USER": os.getenv("BB_DB_USER", "bountyboard"),
        "PASSWORD": secret_setting("BB_DB_PASSWORD"),
        "HOST": os.getenv("BB_DB_HOST", "127.0.0.1"),
        "PORT": os.getenv("BB_DB_PORT", "3306"),
        "OPTIONS": {"charset": "utf8mb4", "init_command": "SET sql_mode='STRICT_TRANS_TABLES'"},
    }
}
if ca_path := os.getenv("BB_DB_SSL_CA"):
    DATABASES["default"]["OPTIONS"].update(ssl={"ca": ca_path}, ssl_mode="VERIFY_IDENTITY")
USE_TZ = True
TIME_ZONE = "UTC"
DATA_UPLOAD_MAX_MEMORY_SIZE = 32 * 1024
DATA_UPLOAD_MAX_NUMBER_FIELDS = 32
DATA_UPLOAD_MAX_NUMBER_FILES = 0
SESSION_COOKIE_AGE = 12 * 60 * 60
SESSION_COOKIE_SECURE = CSRF_COOKIE_SECURE = not LOCAL or SHARED_DEMO
SECURE_SSL_REDIRECT = not LOCAL or SHARED_DEMO
SECURE_SSL_HOST = demo_address.hostname if SHARED_DEMO else None
SECURE_HSTS_SECONDS = 0 if LOCAL else 31536000
SECURE_PROXY_SSL_HEADER = ("HTTP_X_FORWARDED_PROTO", "https") if not LOCAL or SHARED_DEMO else None
X_FRAME_OPTIONS = "DENY"
CSRF_FAILURE_VIEW = "backend.views.csrf_failure"
