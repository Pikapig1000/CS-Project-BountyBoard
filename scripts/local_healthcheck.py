"""Check that Django can use its database account."""
import os
import sys
from pathlib import Path
from urllib.request import Request, urlopen

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
os.environ.setdefault("DJANGO_SETTINGS_MODULE", "backend.settings")

import django

django.setup()

from backend.models import User
from django.conf import settings
from urllib.parse import urlsplit

# Fetch a row so this checks the runtime account's table permissions too.
User.objects.values_list("id", flat=True).first()

headers = {}
if settings.SHARED_DEMO:
    headers = {"Host": urlsplit(settings.DEMO_URL).hostname, "X-Forwarded-Proto": "https"}
request = Request("http://127.0.0.1:5000/api/health", headers=headers)
with urlopen(request, timeout=2) as response:
    if response.status != 200:
        raise RuntimeError("The local web server is not ready.")
