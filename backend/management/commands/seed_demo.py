from django.conf import settings
from django.core.management.base import BaseCommand, CommandError
from django.db import transaction

from backend.models import Application, DEMO_USERS, Task, User


class Command(BaseCommand):
    help = "Prepare local demo logins and repeatable sample tasks."

    @transaction.atomic
    def handle(self, **options):
        if not settings.LOCAL:
            raise CommandError("Demo logins are available only with BB_LOCAL=1.")
        for username, role in DEMO_USERS.items():
            user, _ = User.objects.get_or_create(
                username=username, defaults={"display_name": f"Demo {role.title()}", "role": role}
            )
            if user.role != role:
                raise CommandError(f"The imported account {username} has an unexpected role.")
            user.is_active = True
            if not user.check_password("Password123!"):
                user.set_password("Password123!")
            user.save(update_fields=["is_active", "password"])
        # Serialize repeated seeds against the same host. Existing task progress stays intact.
        host = User.objects.select_for_update().get(username="hostdemo")
        client = User.objects.get(username="clientdemo")
        samples = [
            ("yard", "Mow a small front lawn", "Yard Work", "35.00", "Bring gloves. A mower is provided.", "open"),
            ("pet", "Walk a friendly dog", "Pet Care", "20.00", "A short afternoon walk around the block.", "open"),
            ("childcare", "Help with an afternoon of babysitting", "Childcare", "60.00", "Help supervise two children while their parent works at home.", "open"),
            ("errands", "Help move a bookshelf", "Errands & Moving", "45.00", "Move a bookshelf between two rooms. No vehicle needed.", "open"),
            ("pending", "Water the garden", "Yard Work", "15.00", "An application is ready for the host to review.", "open"),
            ("assigned", "Assemble a small table", "Misc", "40.00", "An accepted task ready for both people to confirm completion.", "assigned"),
            ("completed", "Organize garage shelves", "Misc", "30.00", "A completed task ready for both people to leave reviews.", "completed"),
        ]
        created_count = 0
        for key, title, category, budget, description, status in samples:
            task, created = Task.objects.get_or_create(
                demo_key=f"sample-v1-{key}",
                defaults={
                    "host": host, "title": title, "category": category, "budget": budget,
                    "description": description, "status": status,
                    "assigned_client": client if status in {"assigned", "completed"} else None,
                    "host_completed": status == "completed", "client_completed": status == "completed",
                },
            )
            if created:
                created_count += 1
                if key == "pending" or status in {"assigned", "completed"}:
                    Application.objects.create(
                        task=task, client=client,
                        status="pending" if key == "pending" else "accepted",
                    )
        self.stdout.write(f"Local demo logins are ready. Added {created_count} sample tasks.")
