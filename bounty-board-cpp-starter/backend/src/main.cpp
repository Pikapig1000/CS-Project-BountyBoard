#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <iostream>
#include <string>

std::string createResponse(
    const std::string& body,
    const std::string& contentType
) {
    return
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: " + contentType + "\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n"
        "\r\n" +
        body;
}

int main() {

    // Create the server socket
    int serverSocket = socket(AF_INET, SOCK_STREAM, 0);

    if (serverSocket < 0) {
        std::cerr << "Could not create socket.\n";
        return 1;
    }

    // Allows us to restart the server quickly
    int option = 1;

    setsockopt(
        serverSocket,
        SOL_SOCKET,
        SO_REUSEADDR,
        &option,
        sizeof(option)
    );

    sockaddr_in serverAddress{};

    serverAddress.sin_family = AF_INET;
    serverAddress.sin_addr.s_addr = INADDR_ANY;
    serverAddress.sin_port = htons(5000);

    // Attach server to port 5000
    if (
        bind(
            serverSocket,
            reinterpret_cast<sockaddr*>(&serverAddress),
            sizeof(serverAddress)
        ) < 0
    ) {
        std::cerr << "Could not bind to port 5000.\n";
        close(serverSocket);
        return 1;
    }

    // Start listening
    if (listen(serverSocket, 10) < 0) {
        std::cerr << "Could not listen on port 5000.\n";
        close(serverSocket);
        return 1;
    }

    std::cout << "=================================\n";
    std::cout << "Bounty Board server is running!\n";
    std::cout << "=================================\n";
    std::cout << "Open: http://localhost:5000\n";
    std::cout << "Press Ctrl+C to stop.\n\n";

    while (true) {

        sockaddr_in clientAddress{};
        socklen_t clientSize = sizeof(clientAddress);

        int clientSocket = accept(
            serverSocket,
            reinterpret_cast<sockaddr*>(&clientAddress),
            &clientSize
        );

        if (clientSocket < 0) {
            continue;
        }

        char buffer[4096] = {0};

        recv(
            clientSocket,
            buffer,
            sizeof(buffer) - 1,
            0
        );

        std::string request(buffer);

        std::cout << "Request received.\n";

        std::string response;

        // API endpoint
        if (request.find("GET /api/health ") != std::string::npos) {

            std::string json =
                R"({"message":"Bounty Board C++ backend is working!"})";

            response = createResponse(
                json,
                "application/json"
            );
        }

        // Main webpage
        else {

            std::string html = R"(
<!DOCTYPE html>

<html>

<head>

    <title>Bounty Board</title>

    <style>

        body {
            font-family: Arial, sans-serif;
            background: #f4f5f7;
            color: #17233b;
            margin: 0;
        }

        .container {
            max-width: 900px;
            margin: 70px auto;
            padding: 30px;
        }

        h1 {
            font-size: 60px;
            margin-bottom: 10px;
        }

        .subtitle {
            font-size: 22px;
            margin-bottom: 40px;
        }

        .card {
            background: white;
            padding: 25px;
            border-radius: 12px;
            margin-bottom: 20px;

            box-shadow:
                0 5px 20px
                rgba(0,0,0,0.08);
        }

        #status {
            font-weight: bold;
        }

    </style>

</head>

<body>

<div class="container">

    <h1>Bounty Board</h1>

    <p class="subtitle">
        Find tasks. Apply for work. Get things done.
    </p>

    <div class="card">

        <h2>Server Status</h2>

        <p id="status">
            Checking C++ backend...
        </p>

    </div>

    <div class="card">

        <h2>Task Board</h2>

        <p>
            No tasks yet.
        </p>

    </div>

</div>

<script>

fetch("/api/health")
    .then(response => response.json())
    .then(data => {

        document.getElementById("status")
            .textContent = data.message;

    })
    .catch(error => {

        document.getElementById("status")
            .textContent =
            "Could not connect to server.";

    });

</script>

</body>

</html>
)";

            response = createResponse(
                html,
                "text/html"
            );
        }

        send(
            clientSocket,
            response.c_str(),
            response.size(),
            0
        );

        close(clientSocket);
    }

    close(serverSocket);

    return 0;
}