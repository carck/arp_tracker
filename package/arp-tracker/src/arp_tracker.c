#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <arpa/inet.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/neighbour.h>
#include <net/if_arp.h>
#include <netdb.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <mosquitto.h>

#define MAX_DEVICES 128
#define MAX_HOSTS 128
#define MAC_LENGTH 18
#define DEFAULT_INTERVAL 180
#define DEFAULT_MQTT "192.168.1.5:1883"

struct device {
	char mac[MAC_LENGTH];
	time_t expires;
};

struct app {
	struct device devices[MAX_DEVICES];
	size_t device_count;
	char *hosts[MAX_HOSTS];
	size_t host_count;
	long interval;
	bool debug;
	struct mosquitto *mqtt;
	int wake_fd;
	int probe_fd;
	pthread_mutex_t lock;
};

static volatile sig_atomic_t running = 1;

static void handle_signal(int signal_number)
{
	(void)signal_number;
	running = 0;
}

static void debug_log(const struct app *app, const char *format, ...)
{
	va_list arguments;

	if (!app->debug)
		return;
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
}

static bool normalize_mac(const char *input, char output[MAC_LENGTH])
{
	size_t i;

	if (strlen(input) != MAC_LENGTH - 1)
		return false;

	for (i = 0; i < MAC_LENGTH - 1; i++) {
		if (i % 3 == 2) {
			if (input[i] != ':')
				return false;
		} else {
			if (!isxdigit((unsigned char)input[i]))
				return false;
			output[i] = (char)tolower((unsigned char)input[i]);
		}
	}
	output[MAC_LENGTH - 1] = '\0';
	for (i = 2; i < MAC_LENGTH - 1; i += 3)
		output[i] = ':';
	return true;
}

static struct device *find_device(struct app *app, const char *mac)
{
	size_t i;

	for (i = 0; i < app->device_count; i++) {
		if (strcmp(app->devices[i].mac, mac) == 0)
			return &app->devices[i];
	}
	return NULL;
}

static void mac_object_id(const char *mac, char object_id[13])
{
	size_t source;
	size_t destination = 0;

	for (source = 0; mac[source] != '\0'; source++) {
		if (mac[source] != ':')
			object_id[destination++] = mac[source];
	}
	object_id[destination] = '\0';
}

static int add_targets(struct app *app, const char *value)
{
	char *copy = strdup(value);
	char *save = NULL;
	char *entry;

	if (!copy)
		return -1;

	for (entry = strtok_r(copy, ",", &save); entry;
	     entry = strtok_r(NULL, ",", &save)) {
		char mac[MAC_LENGTH];

		if (!normalize_mac(entry, mac)) {
			fprintf(stderr, "invalid target MAC address: %s\n", entry);
			free(copy);
			return -1;
		}
		if (find_device(app, mac))
			continue;
		if (app->device_count == MAX_DEVICES) {
			fprintf(stderr, "too many target devices (maximum %d)\n",
				MAX_DEVICES);
			free(copy);
			return -1;
		}
		memcpy(app->devices[app->device_count].mac, mac, sizeof(mac));
		app->devices[app->device_count].expires = -1;
		app->device_count++;
	}

	free(copy);
	return 0;
}

static int add_hosts(struct app *app, const char *value)
{
	char *copy = strdup(value);
	char *save = NULL;
	char *entry;
	size_t first_host = app->host_count;

	if (!copy)
		return -1;

	for (entry = strtok_r(copy, ",", &save); entry;
	     entry = strtok_r(NULL, ",", &save)) {
		if (entry[0] == '-') {
			fprintf(stderr, "invalid host: %s\n", entry);
			goto error;
		}
		if (app->host_count == MAX_HOSTS) {
			fprintf(stderr, "too many hosts (maximum %d)\n", MAX_HOSTS);
			goto error;
		}
		app->hosts[app->host_count] = strdup(entry);
		if (!app->hosts[app->host_count])
			goto error;
		app->host_count++;
	}

	free(copy);
	return 0;

error:
	while (app->host_count > first_host)
		free(app->hosts[--app->host_count]);
	free(copy);
	return -1;
}

static int init_probe_socket(struct app *app)
{
	app->probe_fd = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,
			       IPPROTO_ICMP);
	if (app->probe_fd < 0) {
		fprintf(stderr, "cannot create host probe socket: %s\n",
			strerror(errno));
		return -1;
	}
	return 0;
}

static uint16_t icmp_checksum(const struct icmphdr *packet)
{
	const unsigned char *bytes = (const unsigned char *)packet;
	uint32_t sum = 0;
	size_t i;

	for (i = 0; i < sizeof(*packet); i += 2)
		sum += ((uint32_t)bytes[i] << 8) | bytes[i + 1];
	while (sum >> 16)
		sum = (sum & 0xffff) + (sum >> 16);
	return htons((uint16_t)~sum);
}

static int parse_arguments(struct app *app, int argc, char **argv,
			   char **mqtt_address)
{
	int i;

	app->interval = DEFAULT_INTERVAL;
	*mqtt_address = strdup(DEFAULT_MQTT);
	if (!*mqtt_address)
		return -1;

	for (i = 1; i < argc; i++) {
		char *argument = strdup(argv[i]);
		char *separator;
		const char *value;
		char *end;
		long interval;
		int result = 0;

		if (!argument)
			return -1;
		separator = strchr(argument, '=');
		if (!separator || separator == argument) {
			fprintf(stderr, "expected key=value argument: %s\n", argv[i]);
			free(argument);
			return -1;
		}
		*separator++ = '\0';
		value = separator;

		if (strcmp(argument, "target") == 0) {
			result = add_targets(app, value);
		} else if (strcmp(argument, "host") == 0) {
			result = add_hosts(app, value);
		} else if (strcmp(argument, "mqtt") == 0) {
			char *replacement = strdup(value);
			if (!replacement)
				result = -1;
			else {
				free(*mqtt_address);
				*mqtt_address = replacement;
			}
		} else if (strcmp(argument, "interval") == 0) {
			errno = 0;
			interval = strtol(value, &end, 10);
			if (errno || *value == '\0' || *end != '\0' || interval <= 0) {
				fprintf(stderr, "invalid interval: %s\n", value);
				result = -1;
			} else {
				app->interval = interval;
			}
		} else if (strcmp(argument, "debug") == 0) {
			if (strcmp(value, "0") == 0)
				app->debug = false;
			else if (strcmp(value, "1") == 0)
				app->debug = true;
			else {
				fprintf(stderr, "invalid debug value (expected 0 or 1): %s\n",
					value);
				result = -1;
			}
		} else {
			fprintf(stderr, "unknown argument: %s\n", argument);
			result = -1;
		}
		free(argument);
		if (result != 0)
			return -1;
	}

	return 0;
}

static int split_mqtt_address(const char *address, char **host, int *port)
{
	const char *separator = strrchr(address, ':');
	char *end;
	long parsed_port;
	size_t host_length;

	if (!separator || separator == address || separator[1] == '\0') {
		fprintf(stderr, "MQTT address must be host:port: %s\n", address);
		return -1;
	}
	host_length = (size_t)(separator - address);
	*host = malloc(host_length + 1);
	if (!*host)
		return -1;
	memcpy(*host, address, host_length);
	(*host)[host_length] = '\0';

	errno = 0;
	parsed_port = strtol(separator + 1, &end, 10);
	if (errno || *end != '\0' || parsed_port < 1 || parsed_port > 65535) {
		fprintf(stderr, "invalid MQTT port: %s\n", separator + 1);
		free(*host);
		*host = NULL;
		return -1;
	}
	*port = (int)parsed_port;
	return 0;
}

static void publish(struct app *app, const char *topic, const char *payload,
		    bool retain)
{
	int result;

	if (!app->mqtt)
		return;
	result = mosquitto_publish(app->mqtt, NULL, topic, (int)strlen(payload),
				   payload, 0, retain);
	if (result != MOSQ_ERR_SUCCESS && result != MOSQ_ERR_NO_CONN)
		fprintf(stderr, "MQTT publish failed: %s\n",
			mosquitto_strerror(result));
}

static void publish_device(struct app *app, struct device *device)
{
	char object_id[13];
	char topic[160];
	char payload[512];
	const char *state = device->expires == -1 ? "not_home" : "home";

	mac_object_id(device->mac, object_id);

	fprintf(stderr, "publishing device: %s (state: %s)\n", device->mac,
		state);
	snprintf(topic, sizeof(topic), "homeassistant/device_tracker/%s/config",
		 object_id);
	snprintf(payload, sizeof(payload),
		 "{\"state_topic\":\"%s/state\",\"unique_id\":\"arp_%s\","
		 "\"name\":\"Device Tracker %s\",\"payload_home\":\"home\","
		 "\"payload_not_home\":\"not_home\"}",
		 object_id, object_id, device->mac);
	publish(app, topic, payload, false);

	snprintf(topic, sizeof(topic), "%s/state", object_id);
	publish(app, topic, state, true);
}

static void publish_all_devices(struct app *app)
{
	size_t i;

	pthread_mutex_lock(&app->lock);
	for (i = 0; i < app->device_count; i++)
		publish_device(app, &app->devices[i]);
	pthread_mutex_unlock(&app->lock);
}

static void on_connect(struct mosquitto *mqtt, void *userdata, int result)
{
	struct app *app = userdata;

	(void)mqtt;
	if (result != 0) {
		fprintf(stderr, "MQTT connection failed: %s\n",
			mosquitto_connack_string(result));
		return;
	}
	fprintf(stderr, "connected to MQTT broker\n");
	result = mosquitto_subscribe(app->mqtt, NULL, "homeassistant/status", 0);
	if (result != MOSQ_ERR_SUCCESS)
		fprintf(stderr, "MQTT subscribe failed: %s\n",
			mosquitto_strerror(result));
	result = mosquitto_subscribe(app->mqtt, NULL, "homeassistant/door", 0);
	if (result != MOSQ_ERR_SUCCESS)
		fprintf(stderr, "MQTT subscribe failed: %s\n",
			mosquitto_strerror(result));
	publish_all_devices(app);
}

static void on_disconnect(struct mosquitto *mqtt, void *userdata, int result)
{
	(void)mqtt;
	(void)userdata;
	if (result != 0)
		fprintf(stderr, "MQTT disconnected: %s\n",
			mosquitto_strerror(result));
}

static void wake_main_loop(struct app *app)
{
	uint64_t value = 1;
	ssize_t result;

	do {
		result = write(app->wake_fd, &value, sizeof(value));
	} while (result < 0 && errno == EINTR);
	if (result < 0 && errno != EAGAIN)
		fprintf(stderr, "cannot wake main loop: %s\n", strerror(errno));
}

static void on_message(struct mosquitto *mqtt, void *userdata,
		       const struct mosquitto_message *message)
{
	struct app *app = userdata;

	(void)mqtt;
	if (strcmp(message->topic, "homeassistant/door") == 0) {
		wake_main_loop(app);
	} else {
		publish_all_devices(app);
	}
}

static int init_mqtt(struct app *app, const char *address)
{
	char *host = NULL;
	int port;
	int result;

	if (split_mqtt_address(address, &host, &port) != 0)
		return -1;

	app->mqtt = mosquitto_new("arp_tracker", true, app);
	if (!app->mqtt) {
		fprintf(stderr, "could not create MQTT client\n");
		free(host);
		return -1;
	}
	mosquitto_connect_callback_set(app->mqtt, on_connect);
	mosquitto_disconnect_callback_set(app->mqtt, on_disconnect);
	mosquitto_message_callback_set(app->mqtt, on_message);

	result = mosquitto_connect_async(app->mqtt, host, port, 60);
	free(host);
	if (result != MOSQ_ERR_SUCCESS) {
		fprintf(stderr, "MQTT connect setup failed: %s\n",
			mosquitto_strerror(result));
		return -1;
	}
	result = mosquitto_loop_start(app->mqtt);
	if (result != MOSQ_ERR_SUCCESS) {
		fprintf(stderr, "MQTT loop start failed: %s\n",
			mosquitto_strerror(result));
		return -1;
	}
	return 0;
}

static int init_arp(struct app *app)
{
	FILE *arp = fopen("/proc/net/arp", "r");
	char line[256];
	time_t expires = time(NULL) + app->interval;

	if (!arp) {
		fprintf(stderr, "cannot read /proc/net/arp: %s\n", strerror(errno));
		return -1;
	}
	while (fgets(line, sizeof(line), arp)) {
		char ip[64];
		char mac_text[MAC_LENGTH];
		char mac[MAC_LENGTH];
		struct device *device;

		if (sscanf(line, "%63s %*s %*s %17s", ip, mac_text) != 2)
			continue;
		if (!normalize_mac(mac_text, mac))
			continue;
		device = find_device(app, mac);
		if (device) {
			device->expires = expires;
			fprintf(stderr, "device present: %s\n", mac);
		}
	}
	if (ferror(arp)) {
		fprintf(stderr, "error reading /proc/net/arp\n");
		fclose(arp);
		return -1;
	}
	fclose(arp);
	return 0;
}

static int open_neighbour_socket(void)
{
	struct sockaddr_nl address;
	int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);

	if (fd < 0) {
		fprintf(stderr, "cannot create netlink socket: %s\n", strerror(errno));
		return -1;
	}
	memset(&address, 0, sizeof(address));
	address.nl_family = AF_NETLINK;
	address.nl_groups = RTMGRP_NEIGH;
	if (bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0) {
		fprintf(stderr, "cannot bind netlink socket: %s\n", strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

static void update_device(struct app *app, const char *mac, bool present)
{
	struct device *device;
	time_t now = time(NULL);

	pthread_mutex_lock(&app->lock);
	device = find_device(app, mac);
	if (!device) {
		pthread_mutex_unlock(&app->lock);
		return;
	}
	if (present) {
		bool was_away = device->expires == -1;
		device->expires = now + app->interval;
		if (was_away) {
			char object_id[13];
			char topic[32];

			mac_object_id(mac, object_id);
			snprintf(topic, sizeof(topic), "%s/state", object_id);
			publish(app, topic, "home", true);
			fprintf(stderr, "device present: %s\n", mac);
		}
	}
	pthread_mutex_unlock(&app->lock);
}

static void handle_neighbour_message(struct app *app,
				     const struct nlmsghdr *header)
{
	const struct ndmsg *neighbour;
	const struct rtattr *attribute;
	int remaining;
	char mac[MAC_LENGTH];
	bool found_mac = false;
	bool present;

	if (header->nlmsg_type != RTM_NEWNEIGH)
		return;
	if (header->nlmsg_len < NLMSG_LENGTH(sizeof(*neighbour)))
		return;

	neighbour = NLMSG_DATA(header);
	remaining = (int)header->nlmsg_len - (int)NLMSG_LENGTH(sizeof(*neighbour));
	attribute = (const struct rtattr *)((const char *)neighbour +
					    NLMSG_ALIGN(sizeof(*neighbour)));
	for (; RTA_OK(attribute, remaining);
	     attribute = RTA_NEXT(attribute, remaining)) {
		const unsigned char *address;
		if (attribute->rta_type != NDA_LLADDR || RTA_PAYLOAD(attribute) < 6)
			continue;
		address = RTA_DATA(attribute);
		snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x",
			 address[0], address[1], address[2], address[3],
			 address[4], address[5]);
		found_mac = true;
		break;
	}
	if (!found_mac)
		return;

	present = (neighbour->ndm_state & NUD_REACHABLE) != 0;
	if (!present)
		return;
	update_device(app, mac, present);
}

static void read_neighbour_events(struct app *app, int fd)
{
	union {
		struct nlmsghdr alignment;
		char data[8192];
	} buffer;
	ssize_t length = recv(fd, buffer.data, sizeof(buffer.data), 0);
	int remaining;
	struct nlmsghdr *header;

	if (length < 0) {
		if (errno != EINTR)
			fprintf(stderr, "netlink receive failed: %s\n", strerror(errno));
		return;
	}
	remaining = (int)length;
	for (header = (struct nlmsghdr *)buffer.data;
	     NLMSG_OK(header, remaining);
	     header = NLMSG_NEXT(header, remaining))
		handle_neighbour_message(app, header);
}

static void check_away_devices(struct app *app)
{
	size_t i;
	time_t now = time(NULL);

	pthread_mutex_lock(&app->lock);
	for (i = 0; i < app->device_count; i++) {
		struct device *device = &app->devices[i];
		if (device->expires > 0 && now >= device->expires) {
			char object_id[13];
			char topic[32];

			mac_object_id(device->mac, object_id);
			snprintf(topic, sizeof(topic), "%s/state", object_id);
			device->expires = -1;
			publish(app, topic, "not_home", true);
			fprintf(stderr, "device away: %s\n", device->mac);
		}
	}
	pthread_mutex_unlock(&app->lock);
}

static void probe_hosts(struct app *app)
{
	static uint16_t sequence;
	size_t i;

	for (i = 0; i < app->host_count; i++) {
		struct addrinfo hints = {0};
		struct addrinfo *addresses = NULL;
		struct icmphdr packet = {0};
		int result;
		ssize_t sent;

		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_RAW;
		hints.ai_protocol = IPPROTO_ICMP;
		result = getaddrinfo(app->hosts[i], NULL, &hints, &addresses);
		if (result != 0)
			continue;
		packet.type = ICMP_ECHO;
		packet.code = 0;
		packet.un.echo.id = htons((uint16_t)getpid());
		packet.un.echo.sequence = htons(++sequence);
		packet.checksum = icmp_checksum(&packet);
		sent = sendto(app->probe_fd, &packet, sizeof(packet), 0,
			      addresses->ai_addr, addresses->ai_addrlen);
		if (sent < 0)
			debug_log(app, "cannot send probe to %s: %s\n",
				app->hosts[i], strerror(errno));
		freeaddrinfo(addresses);
	}
}

static void drain_probe_replies(struct app *app)
{
	char buffer[512];

	for (;;) {
		ssize_t length = recv(app->probe_fd, buffer, sizeof(buffer), 0);

		if (length >= 0 || errno == EINTR)
			continue;
		if (errno != EAGAIN && errno != EWOULDBLOCK)
			fprintf(stderr, "cannot read probe socket: %s\n",
				strerror(errno));
		return;
	}
}

static int run(struct app *app, int neighbour_fd)
{
	static const char *const descriptor_names[] = {
		"neighbour socket",
		"wake fd",
		"probe socket",
	};
	static const short error_events[] = {
		POLLERR | POLLHUP | POLLNVAL,
		POLLERR | POLLHUP | POLLNVAL,
		POLLHUP | POLLNVAL,
	};
	struct pollfd descriptors[3] = {
		{
			.fd = neighbour_fd,
			.events = POLLIN,
		},
		{
			.fd = app->wake_fd,
			.events = POLLIN,
		},
		{
			.fd = app->probe_fd,
			.events = POLLIN,
		},
	};
	time_t next_probe = 0;
	time_t next_away_check = 0;
	unsigned int probe_rounds = 0;

	while (running) {
		int result = poll(descriptors, 3, 1000);
		time_t now = time(NULL);
		bool door_event = false;

		if (result < 0 && errno != EINTR) {
			fprintf(stderr, "poll failed: %s\n", strerror(errno));
			return -1;
		}
		if (result > 0) {
			size_t i;

			for (i = 0; i < 3; i++) {
				if (descriptors[i].revents & error_events[i]) {
					fprintf(stderr,
						"%s poll error (revents: 0x%x)\n",
						descriptor_names[i],
						descriptors[i].revents);
					return -1;
				}
			}
			if (descriptors[0].revents & POLLIN)
				read_neighbour_events(app, neighbour_fd);
			if (descriptors[1].revents & POLLIN) {
				uint64_t value;
				ssize_t length;

				do {
					length = read(app->wake_fd, &value,
						      sizeof(value));
				} while (length < 0 && errno == EINTR);
				if (length < 0 && errno != EAGAIN)
					fprintf(stderr,
						"cannot read main loop wake: %s\n",
						strerror(errno));
				door_event = true;
			}
			if (descriptors[2].revents & (POLLIN | POLLERR))
				drain_probe_replies(app);
		}

		if (now >= next_away_check) {
			check_away_devices(app);
			next_away_check = now + 10;
		}
		if (door_event) {
			probe_rounds = 10;
			next_probe = now;
		}
		if (probe_rounds > 0 && now >= next_probe) {
			probe_hosts(app);
			probe_rounds--;
			next_probe = now + 1;
		}
	}
	return 0;
}

static void cleanup(struct app *app, bool mqtt_library_initialized)
{
	size_t i;

	if (app->mqtt) {
		mosquitto_disconnect(app->mqtt);
		mosquitto_loop_stop(app->mqtt, true);
		mosquitto_destroy(app->mqtt);
	}
	if (app->wake_fd >= 0)
		close(app->wake_fd);
	if (app->probe_fd >= 0)
		close(app->probe_fd);
	for (i = 0; i < app->host_count; i++)
		free(app->hosts[i]);
	pthread_mutex_destroy(&app->lock);
	if (mqtt_library_initialized)
		mosquitto_lib_cleanup();
}

int main(int argc, char **argv)
{
	struct app app = {0};
	struct sigaction action = {0};
	char *mqtt_address = NULL;
	int neighbour_fd;
	int result = EXIT_FAILURE;
	bool mqtt_library_initialized = false;

	app.wake_fd = -1;
	app.probe_fd = -1;
	if (pthread_mutex_init(&app.lock, NULL) != 0) {
		fprintf(stderr, "cannot initialize mutex\n");
		return EXIT_FAILURE;
	}
	if (parse_arguments(&app, argc, argv, &mqtt_address) != 0)
		goto done;
	if (init_probe_socket(&app) != 0)
		goto done;
	if (app.device_count == 0)
		fprintf(stderr, "no target MAC addresses configured\n");
	if (init_arp(&app) != 0)
		goto done;

	app.wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (app.wake_fd < 0) {
		fprintf(stderr, "cannot create main loop wake fd: %s\n",
			strerror(errno));
		goto done;
	}
	if (mosquitto_lib_init() != MOSQ_ERR_SUCCESS) {
		fprintf(stderr, "cannot initialize MQTT library\n");
		goto done;
	}
	mqtt_library_initialized = true;
	if (init_mqtt(&app, mqtt_address) != 0)
		goto done;
	neighbour_fd = open_neighbour_socket();
	if (neighbour_fd < 0)
		goto done;

	action.sa_handler = handle_signal;
	sigemptyset(&action.sa_mask);
	if (sigaction(SIGINT, &action, NULL) < 0 ||
	    sigaction(SIGTERM, &action, NULL) < 0) {
		fprintf(stderr, "cannot register signal handlers: %s\n",
			strerror(errno));
		close(neighbour_fd);
		goto done;
	}
	fprintf(stderr,
		"ARP tracker started (tracking %zu device%s; away interval: %ld seconds)\n",
		app.device_count, app.device_count == 1 ? "" : "s",
		app.interval);
	if (run(&app, neighbour_fd) != 0) {
		close(neighbour_fd);
		goto done;
	}
	close(neighbour_fd);
	result = EXIT_SUCCESS;

done:
	cleanup(&app, mqtt_library_initialized);
	free(mqtt_address);
	return result;
}
