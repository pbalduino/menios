// Exercise the unmodified userspace UDP commands with the host socket API.
int netctl_udp(int argc, char** argv);
int main(int argc, char** argv) { return netctl_udp(argc, argv); }
