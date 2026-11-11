from django.urls import path

from . import views

urlpatterns = [
    path("", views.asset, {"filename": "index.html"}),
    path("index.html", views.asset, {"filename": "index.html"}),
    path("app.js", views.asset, {"filename": "app.js"}),
    path("style.css", views.asset, {"filename": "style.css"}),
    path("api/health", views.health),
    path("api/me", views.me),
    path("api/users/<str:username>", views.profile),
    path("api/login", views.login),
    path("api/logout", views.logout),
    path("api/register", views.register),
    path("api/tasks", views.tasks),
    path("api/tasks/<int:task_id>/apply", views.apply),
    path("api/tasks/<int:task_id>/complete", views.complete),
    path("api/applications/<int:application_id>/decision", views.decide),
    path("api/reviews", views.review_task),
    path("api/activity", views.activity),
]
