from django.contrib.auth.models import AbstractUser
from django.db import models
from django.db.models import Q
from django.utils import timezone

DEMO_USERS = {"hostdemo": "host", "clientdemo": "client"}


class User(AbstractUser):
    display_name = models.CharField(max_length=120)
    role = models.CharField(max_length=6, choices=[("host", "Host"), ("client", "Client")])
    bio = models.TextField(blank=True)

    class Meta:
        constraints = [models.CheckConstraint(condition=Q(role__in=["host", "client"]), name="user_role")]


class Task(models.Model):
    demo_key = models.CharField(max_length=64, unique=True, null=True, blank=True)
    host = models.ForeignKey(User, on_delete=models.PROTECT, related_name="posted_tasks")
    assigned_client = models.ForeignKey(
        User, on_delete=models.PROTECT, null=True, blank=True, related_name="assigned_tasks"
    )
    title = models.CharField(max_length=200)
    description = models.TextField()
    category = models.CharField(max_length=80)
    budget = models.DecimalField(max_digits=12, decimal_places=2)
    payment_method = models.CharField(max_length=80, default="Cash")
    deadline = models.DateField(null=True, blank=True)
    status = models.CharField(max_length=10, default="open")
    host_completed = models.BooleanField(default=False)
    client_completed = models.BooleanField(default=False)
    created_at = models.DateTimeField(default=timezone.now)
    updated_at = models.DateTimeField(auto_now=True)

    class Meta:
        indexes = [models.Index(fields=["status", "id"])]
        constraints = [
            models.CheckConstraint(condition=Q(budget__gte=0), name="nonnegative_budget"),
            models.CheckConstraint(
                condition=Q(status__in=["open", "assigned", "completed", "cancelled"]),
                name="task_status",
            ),
        ]


class Application(models.Model):
    task = models.ForeignKey(Task, on_delete=models.CASCADE, related_name="applications")
    client = models.ForeignKey(User, on_delete=models.PROTECT)
    status = models.CharField(max_length=8, default="pending")
    created_at = models.DateTimeField(default=timezone.now)
    updated_at = models.DateTimeField(auto_now=True)

    class Meta:
        constraints = [
            models.UniqueConstraint(fields=["task", "client"], name="unique_application"),
            models.CheckConstraint(condition=Q(status__in=["pending", "accepted", "rejected"]), name="application_status"),
        ]


class Review(models.Model):
    task = models.ForeignKey(Task, on_delete=models.CASCADE, related_name="reviews")
    reviewer = models.ForeignKey(User, on_delete=models.PROTECT, related_name="given_reviews")
    reviewed_user = models.ForeignKey(User, on_delete=models.PROTECT, related_name="received_reviews")
    rating = models.PositiveSmallIntegerField()
    comment = models.TextField(blank=True)
    created_at = models.DateTimeField(default=timezone.now)

    class Meta:
        constraints = [
            models.UniqueConstraint(fields=["task", "reviewer", "reviewed_user"], name="unique_review"),
            models.CheckConstraint(condition=Q(rating__range=(1, 5)), name="review_rating"),
        ]


class AuthAttempt(models.Model):
    address = models.GenericIPAddressField()
    window = models.DateTimeField(db_index=True)
    count = models.PositiveIntegerField(default=0)

    class Meta:
        constraints = [models.UniqueConstraint(fields=["address", "window"], name="unique_auth_window")]
