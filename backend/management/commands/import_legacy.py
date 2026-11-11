import sqlite3
from contextlib import closing
from datetime import date, datetime, timezone
from decimal import Decimal
from pathlib import Path

from django.core.exceptions import ValidationError
from django.core.management.base import BaseCommand, CommandError
from django.db import IntegrityError, transaction

from backend.models import Application, Review, Task, User


def utc_timestamp(value):
    stamp = datetime.fromisoformat(value)
    return stamp.astimezone(timezone.utc) if stamp.tzinfo else stamp.replace(tzinfo=timezone.utc)


class Command(BaseCommand):
    help = "Copy a reconciled SQLite snapshot into an empty marketplace database."

    def add_arguments(self, parser):
        parser.add_argument("snapshot", type=Path)

    @transaction.atomic
    def handle(self, snapshot, **options):
        if any(model.objects.exists() for model in (User, Task, Application, Review)):
            raise CommandError("Import requires an empty marketplace database.")
        try:
            with closing(sqlite3.connect(snapshot.resolve().as_uri() + "?mode=ro", uri=True)) as source:
                source.row_factory = sqlite3.Row
                source.execute("BEGIN")
                self.copy(source)
        except (sqlite3.Error, IntegrityError, ValueError, ValidationError, ArithmeticError) as exc:
            raise CommandError(f"Import rolled back: {exc}") from exc
        self.stdout.write(self.style.SUCCESS("Legacy import committed."))

    def copy(self, source):
        for row in source.execute("SELECT * FROM users"):
            user = User(
                id=row["id"], username=row["username"].lower(), display_name=row["display_name"],
                role=row["role"], bio=row["bio"], is_active=bool(row["enabled"]),
                date_joined=utc_timestamp(row["created_at"]),
            )
            user.set_unusable_password()
            user.full_clean()
            user.save(force_insert=True)
        for row in source.execute("SELECT * FROM tasks"):
            task = Task(
                id=row["id"], host_id=row["host_id"], assigned_client_id=row["assigned_client_id"],
                title=row["title"], description=row["description"], category=row["category"],
                budget=Decimal(str(row["budget"])).quantize(Decimal("0.01")),
                payment_method=row["payment_method"], deadline=date.fromisoformat(row["deadline"]) if row["deadline"] else None,
                status=row["status"], host_completed=bool(row["host_completed"]),
                client_completed=bool(row["client_completed"]), created_at=utc_timestamp(row["created_at"]),
            )
            task.full_clean(exclude=["updated_at"])
            task.save(force_insert=True)
            Task.objects.filter(pk=task.pk).update(updated_at=utc_timestamp(row["updated_at"]))
        for row in source.execute("SELECT * FROM applications"):
            application = Application.objects.create(
                id=row["id"], task_id=row["task_id"], client_id=row["client_id"],
                status=row["status"], created_at=utc_timestamp(row["created_at"]),
            )
            Application.objects.filter(pk=application.pk).update(updated_at=utc_timestamp(row["updated_at"]))
        for row in source.execute("SELECT * FROM reviews"):
            Review.objects.create(
                id=row["id"], task_id=row["task_id"], reviewer_id=row["reviewer_id"],
                reviewed_user_id=row["reviewed_user_id"], rating=row["rating"], comment=row["comment"],
                created_at=utc_timestamp(row["created_at"]),
            )
        for table, model in (
            ("users", User), ("tasks", Task), ("applications", Application), ("reviews", Review)
        ):
            expected = source.execute(f"SELECT COUNT(*) FROM {table}").fetchone()[0]
            if model.objects.count() != expected:
                raise CommandError(f"Count mismatch for {table}. Import rolled back.")
            self.stdout.write(f"{table}: {expected}")
