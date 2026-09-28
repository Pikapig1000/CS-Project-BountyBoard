# Bounty Board — C++ Starter

This starter gives you:

- A C++17 backend
- A local HTTP server at `http://localhost:5000`
- A basic HTML/CSS/JavaScript frontend
- A `/api/health` API endpoint
- CMake build configuration
- VS Code extension recommendations

## Prerequisites

You need:

- VS Code
- Git
- CMake 3.20+
- A C++17 compiler
- Internet access the first time CMake configures the project

Recommended VS Code extensions:

- C/C++ by Microsoft
- CMake Tools by Microsoft

## Open the project

1. Unzip this folder.
2. In VS Code, choose **File -> Open Folder**.
3. Select `bounty-board-cpp-starter`.
4. Install the recommended extensions if prompted.

## Configure

Open the VS Code terminal in the project folder:

```bash
cmake -S . -B build
```

The first configuration downloads `cpp-httplib`, the lightweight HTTP library used by the C++ backend.

## Build

```bash
cmake --build build
```

## Run

### Windows with Visual Studio Build Tools

Usually:

```powershell
.\build\Debug\bounty_board_server.exe
```

If you built Release instead, use the executable under `build\Release`.

### macOS / Linux / Ninja / Makefiles

Usually:

```bash
./build/bounty_board_server
```

## Open Bounty Board

Visit:

```text
http://localhost:5000
```

You should see:

```text
Bounty Board C++ backend is working!
```

## Project structure

```text
bounty-board-cpp-starter/
├── backend/
│   └── src/
│       └── main.cpp
├── frontend/
│   ├── index.html
│   ├── style.css
│   └── app.js
├── .vscode/
│   ├── extensions.json
│   └── tasks.json
├── CMakeLists.txt
├── .gitignore
└── README.md
```

## Good next steps

1. Create a `Task` model.
2. Add `GET /api/tasks`.
3. Display sample tasks on the frontend.
4. Add SQLite.
5. Save and load tasks from SQLite.
6. Add account registration/login.
7. Add task applications.
8. Add ratings/reviews.
9. Add recommendations after the core workflow works.

## Git

```bash
git init
git add .
git commit -m "Initial Bounty Board C++ starter"
```
