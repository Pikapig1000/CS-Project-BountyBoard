"""Migrate the local demo and seed a fresh database."""
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
os.environ.setdefault("DJANGO_SETTINGS_MODULE", "backend.settings")

import django

django.setup()

from django.conf import settings
from django.core.management import call_command
from django.core.management.base import CommandError

from backend.models import User


def main():
    if not settings.LOCAL:
        raise CommandError("The demo setup requires BB_LOCAL=1.")
    call_command("migrate", interactive=False)
    if not User.objects.exists():
        call_command("seed_demo")
    else:
        print("Existing database ready. Your test progress has been preserved.")


if __name__ == "__main__":
    main()
