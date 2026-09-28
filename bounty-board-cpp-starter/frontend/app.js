async function checkBackend() {
    const status = document.getElementById("server-status");

    try {
        const response = await fetch("/api/health");

        if (!response.ok) {
            throw new Error(`HTTP ${response.status}`);
        }

        const data = await response.json();
        status.textContent = data.message;
    } catch (error) {
        console.error(error);
        status.textContent = "Could not connect to the C++ backend.";
    }
}

checkBackend();
