# The systemd services for running the rPi jobs

Make sure to update the paths to the executables (`ExecStart`, `WorkingDirectory` etc.) for the server, receiver and uploader.

Systemd is used, in place of a containerized application, mainly because I just wanted to learn about maintaining and making systemd jobs. If containerizing, Podman could have been a reasonable engine in place of the docker daemon, as it does not consume ram, unlike docker, which is important when I am running on a rPi Zero 2 with 512MB RAM
