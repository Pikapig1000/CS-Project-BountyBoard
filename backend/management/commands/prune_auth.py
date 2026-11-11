from datetime import timedelta

from django.contrib.sessions.models import Session
from django.core.management.base import BaseCommand
from django.utils import timezone

from backend.models import AuthAttempt


class Command(BaseCommand):
    help = "Delete expired sessions and old sign-in rate-limit records."

    def handle(self, **options):
        now = timezone.now()
        Session.objects.filter(expire_date__lte=now).delete()
        AuthAttempt.objects.filter(window__lt=now - timedelta(days=1)).delete()
