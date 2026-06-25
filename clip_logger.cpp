#include <cstdlib>
#include <iostream>

int main() {
    const char* session = getenv("XDG_SESSION_TYPE");

    if (!session) {
        std::cerr << "Cannot determine session type.\n";
        return 1;
    }

    std::string type(session);

    if (type == "x11") {
        std::cout << "Detected X11\n";

        system(
            "while true; do "
            "xclip -o -selection clipboard 2>/dev/null >> clipboard.log; "
            "echo >> clipboard.log; "
            "sleep 1; "
            "done"
        );
    }
    else if (type == "wayland") {
        std::cout << "Detected Wayland\n";

        system(
            "while true; do "
            "wl-paste 2>/dev/null >> clipboard.log; "
            "echo >> clipboard.log; "
            "sleep 1; "
            "done"
        );
    }
    else {
        std::cerr << "Unknown session type: " << type << "\n";
        return 1;
    }

    // Runs only after the logging command exits
    system("sort -u clipboard.log -o clipboard.log");

    std::cout << "Deduplicated clipboard.log\n";
    return 0;
}