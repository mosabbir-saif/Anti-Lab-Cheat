#include <iostream>
#include <libudev.h>
#include <unistd.h>
#include <sys/select.h>
#include <map>
#include <ctime>
#include <cstring>

using namespace std;

map<string, time_t> connectedDevices;

string bdTimeString(time_t ts)
{
    char buffer[64];

    tm *local = localtime(&ts);

    strftime(
        buffer,
        sizeof(buffer),
        "%Y-%m-%d %H:%M:%S",
        local
    );

    return string(buffer);
}

int main()
{
    time_t programStart = time(nullptr);

    struct udev *udev = udev_new();

    if (!udev)
    {
        cerr << "Failed to create udev context\n";
        return 1;
    }

    cout << "====================================\n";
    cout << " USB Monitoring Started\n";
    cout << " Start Time (BD): "
         << bdTimeString(programStart)
         << "\n";
    cout << "====================================\n\n";

    // Enumerate devices already present
    struct udev_enumerate *enumerate =
        udev_enumerate_new(udev);

    udev_enumerate_add_match_subsystem(
        enumerate,
        "block"
    );

    udev_enumerate_scan_devices(enumerate);

    struct udev_list_entry *devices =
        udev_enumerate_get_list_entry(enumerate);

    struct udev_list_entry *entry;

    udev_list_entry_foreach(entry, devices)
    {
        const char *path =
            udev_list_entry_get_name(entry);

        struct udev_device *dev =
            udev_device_new_from_syspath(
                udev,
                path
            );

        const char *devnode =
            udev_device_get_devnode(dev);

        if (devnode &&
            strstr(devnode, "/dev/sd"))
        {
            connectedDevices[devnode] =
                programStart;

            cout << "[STARTUP DETECTED]\n";
            cout << "Device : "
                 << devnode << "\n";
            cout << "Time   : "
                 << bdTimeString(programStart)
                 << "\n\n";
        }

        udev_device_unref(dev);
    }

    udev_enumerate_unref(enumerate);

    // Create monitor
    struct udev_monitor *mon =
        udev_monitor_new_from_netlink(
            udev,
            "udev"
        );

    udev_monitor_filter_add_match_subsystem_devtype(
        mon,
        "block",
        NULL
    );

    udev_monitor_enable_receiving(mon);

    int fd =
        udev_monitor_get_fd(mon);

    while (true)
    {
        fd_set fds;

        FD_ZERO(&fds);
        FD_SET(fd, &fds);

        int ret =
            select(
                fd + 1,
                &fds,
                NULL,
                NULL,
                NULL
            );

        if (ret > 0 &&
            FD_ISSET(fd, &fds))
        {
            struct udev_device *dev =
                udev_monitor_receive_device(mon);

            if (!dev)
                continue;

            const char *action =
                udev_device_get_action(dev);

            const char *devnode =
                udev_device_get_devnode(dev);

            if (devnode &&
                strstr(devnode, "/dev/sd"))
            {
                if (action &&
                    strcmp(action, "add") == 0)
                {
                    time_t now =
                        time(nullptr);

                    connectedDevices[devnode] =
                        now;

                    cout << "[CONNECTED]\n";
                    cout << "Device : "
                         << devnode << "\n";
                    cout << "Time   : "
                         << bdTimeString(now)
                         << "\n\n";
                }

                else if (action &&
                         strcmp(action, "remove") == 0)
                {
                    time_t now =
                        time(nullptr);

                    auto it =
                        connectedDevices.find(
                            devnode
                        );

                    if (it != connectedDevices.end())
                    {
                        long long duration =
                            now - it->second;

                        cout << "[REMOVED]\n";
                        cout << "Device      : "
                             << devnode << "\n";

                        cout << "Connected   : "
                             << bdTimeString(
                                    it->second
                                )
                             << "\n";

                        cout << "Disconnected: "
                             << bdTimeString(now)
                             << "\n";

                        cout << "Duration    : "
                             << duration
                             << " seconds\n\n";

                        connectedDevices.erase(it);
                    }
                }
            }

            udev_device_unref(dev);
        }
    }

    udev_monitor_unref(mon);
    udev_unref(udev);

    return 0;
}