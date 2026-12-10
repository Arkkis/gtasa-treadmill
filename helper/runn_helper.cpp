// helper/runn_helper.cpp -- treadmill_sensor: the belt speed of an NPE Runn treadmill sensor (Bluetooth LE, Fitness Machine
// service) for the game plugin. A small Linux program that lies beside treadmill.asi; the plugin starts it when a treadmill
// session begins and reads its output from a local TCP connection (--port); it ends when the game stops reading.
// Why a program of its own: the game runs under Wine, and Wine gives a Windows program no way to the sensor (its Bluetooth API
// cannot subscribe to notifications, it has no Unix sockets, and Linux system calls are caught). This one talks to BlueZ, the
// Linux Bluetooth service, over the D-Bus system bus; the little of D-Bus it needs is written out here, so it needs no library.
//
//   treadmill_sensor [--port N] [--address AA:BB:CC:DD:EE:FF] [--name Runn] [--fake KMH]      (no --port: prints the lines)
//
// Output, five times a second: RUNN1 <km/h> <incline %> <1 = sensor connected> <status text>
#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include <strings.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

typedef int SOCKET;
typedef uint32_t DWORD;
static const int INVALID_SOCKET = -1;
static DWORD
GetTickCount() {
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (DWORD)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
static void
Sleep(int ms) {
	usleep(ms * 1000);
}

namespace runn {

struct State {
	std::atomic<float> kmh{ 0 }, incline{ 0 };
	std::atomic<DWORD> lastData{ 0 }; // GetTickCount of the last speed the sensor sent
	std::atomic<bool> connected{ false }, stop{ false };
	char status[96] = "Sensor: starting";     // for the screen
	char address[32] = "", name[32] = "Runn"; // which sensor: this address, or else the first whose name starts so
};

// ---- D-Bus wire format (little endian), only what is needed here
struct Rd {
	const uint8_t *b;
	size_t p, n;
	bool ok = true;
	void
	al(size_t a) {
		p = (p + a - 1) / a * a;
	}
	uint32_t
	u32() {
		al(4);
		if(p + 4 > n) {
			ok = false;
			return 0;
		}
		uint32_t v;
		memcpy(&v, b + p, 4);
		p += 4;
		return v;
	}
	std::string
	str() {
		uint32_t l = u32();
		if(!ok || p + l + 1 > n) {
			ok = false;
			return "";
		}
		std::string s((const char *)b + p, l);
		p += l + 1;
		return s;
	}
	std::string
	sig() {
		if(p >= n) {
			ok = false;
			return "";
		}
		uint8_t l = b[p++];
		if(p + l + 1 > n) {
			ok = false;
			return "";
		}
		std::string s((const char *)b + p, l);
		p += l + 1;
		return s;
	}
	static const char *
	next(const char *t) { // past one complete type
		if(*t == 'a') return next(t + 1);
		if(*t == '(' || *t == '{') {
			char c = *t == '(' ? ')' : '}';
			for(t++; *t && *t != c;) t = next(t);
			return *t ? t + 1 : t;
		}
		return *t ? t + 1 : t;
	}
	static size_t
	alignOf(char c) {
		switch(c) {
		case 'y':
		case 'g':
		case 'v': return 1;
		case 'n':
		case 'q': return 2;
		case 'x':
		case 't':
		case 'd':
		case '(':
		case '{': return 8;
		default: return 4;
		}
	}
	void
	skip(const char *t) { // the value of the one complete type at t
		switch(*t) {
		case 'y': p += 1; break;
		case 'n':
		case 'q':
			al(2);
			p += 2;
			break;
		case 'b':
		case 'u':
		case 'i':
		case 'h':
			al(4);
			p += 4;
			break;
		case 'x':
		case 't':
		case 'd':
			al(8);
			p += 8;
			break;
		case 's':
		case 'o': str(); break;
		case 'g': sig(); break;
		case 'v': {
			std::string s = sig();
			if(ok) skip(s.c_str());
			break;
		}
		case 'a': {
			uint32_t l = u32();
			al(alignOf(t[1]));
			p += l;
			break;
		}
		case '(':
		case '{': {
			char c = *t == '(' ? ')' : '}';
			al(8);
			for(t++; *t && *t != c && ok; t = next(t)) skip(t);
			break;
		}
		default: ok = false;
		}
		if(p > n) ok = false;
	}
};
struct Msg {
	int type = 0;
	uint32_t replyTo = 0;
	std::string path, iface, member, error;
	std::vector<uint8_t> body;
};

struct Bus {
	SOCKET s = INVALID_SOCKET;
	uint32_t serial = 0;
	std::vector<uint8_t> in;
	std::function<void(const Msg &)> onSignal;
	std::atomic<bool> *stop = 0;

	void
	Close() {
		if(s != INVALID_SOCKET) close(s);
		s = INVALID_SOCKET;
		in.clear();
	}
	bool
	Line(std::string &l) { // one line of the text handshake
		l.clear();
		char c;
		for(;;) {
			fd_set f;
			FD_ZERO(&f);
			FD_SET(s, &f);
			timeval tv = { 3, 0 };
			if(select(s + 1, &f, 0, 0, &tv) <= 0 || recv(s, &c, 1, 0) != 1) return false;
			if(c == '\n') return true;
			if(c != '\r') l += c;
		}
	}
	bool
	Put(const std::string &t) {
		return send(s, t.data(), t.size(), MSG_NOSIGNAL) == (int)t.size();
	}
	bool
	Open() {
		Close();
		sockaddr_un a = {};
		a.sun_family = AF_UNIX;
		snprintf(a.sun_path, sizeof a.sun_path, "/run/dbus/system_bus_socket");
		s = socket(AF_UNIX, SOCK_STREAM, 0);
		if(s == INVALID_SOCKET) return false;
		if(connect(s, (sockaddr *)&a, sizeof a)) {
			Close();
			return false;
		}
		// who we are: the bus checks it against the socket's owner
		std::string uid = std::to_string(getuid()), hex, l;
		char b[8];
		for(char c : uid) {
			snprintf(b, sizeof b, "%02x", c);
			hex += b;
		}
		if(!Put(std::string("\0", 1) + "AUTH EXTERNAL" + (hex.empty() ? "" : " " + hex) + "\r\n") || !Line(l)) {
			Close();
			return false;
		}
		if(!l.compare(0, 4, "DATA")) {
			if(!Put("DATA\r\n") || !Line(l)) {
				Close();
				return false;
			}
		}
		if(l.compare(0, 2, "OK") || !Put("BEGIN\r\n")) {
			Close();
			return false;
		}
		Msg r;
		return Call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", 0, &r, 3000);
	}
	// a method call with no argument or one string; waits for its answer, handling the signals that come meanwhile
	bool
	Call(const char *dest, const std::string &path, const char *iface, const char *member, const char *arg, Msg *reply, int ms) {
		if(s == INVALID_SOCKET) return false;
		std::vector<uint8_t> f, body, m;
		auto u32 = [](std::vector<uint8_t> &v, uint32_t x) {
			while(v.size() % 4) v.push_back(0);
			for(int i = 0; i < 4; i++) v.push_back((uint8_t)(x >> (8 * i)));
		};
		auto text = [&](std::vector<uint8_t> &v, const std::string &t) {
			u32(v, (uint32_t)t.size());
			v.insert(v.end(), t.begin(), t.end());
			v.push_back(0);
		};
		auto field = [&](uint8_t code, char type, const std::string &val) {
			while(f.size() % 8) f.push_back(0);
			f.push_back(code);
			f.push_back(1);
			f.push_back((uint8_t)type);
			f.push_back(0);
			if(type == 'g') {
				f.push_back((uint8_t)val.size());
				f.insert(f.end(), val.begin(), val.end());
				f.push_back(0);
			} else
				text(f, val);
		};
		field(1, 'o', path);
		field(2, 's', iface);
		field(3, 's', member);
		field(6, 's', dest);
		if(arg) {
			field(8, 'g', "s");
			text(body, arg);
		}
		uint32_t my = ++serial;
		m = { 'l', 1, 0, 1 };
		u32(m, (uint32_t)body.size());
		u32(m, my);
		u32(m, (uint32_t)f.size());
		m.insert(m.end(), f.begin(), f.end());
		while(m.size() % 8) m.push_back(0);
		m.insert(m.end(), body.begin(), body.end());
		if(send(s, m.data(), m.size(), MSG_NOSIGNAL) != (int)m.size()) {
			Close();
			return false;
		}
		return Pump(ms, my, reply) && reply->type == 2;
	}
	// reads messages for up to ms; true as soon as the answer to `wait` has come (never, with wait 0)
	bool
	Pump(int ms, uint32_t wait, Msg *reply) {
		DWORD end = GetTickCount() + ms;
		for(;;) {
			while(in.size() >= 16) {
				uint32_t bl, fl;
				memcpy(&bl, &in[4], 4);
				memcpy(&fl, &in[12], 4);
				size_t head = 16 + (fl + 7) / 8 * 8, total = head + bl;
				if(in[0] != 'l' || total > (64u << 20)) {
					Close();
					return false;
				}
				if(in.size() < total) break;
				Msg m;
				m.type = in[1];
				Rd r{ in.data(), 16, 16 + fl };
				while(r.ok && r.p < r.n) {
					r.al(8);
					if(r.p >= r.n) break;
					uint8_t code = r.b[r.p++];
					std::string sg = r.sig();
					if(!r.ok) break;
					if(sg == "s" || sg == "o") {
						std::string v = r.str();
						if(code == 1)
							m.path = v;
						else if(code == 2)
							m.iface = v;
						else if(code == 3)
							m.member = v;
						else if(code == 4)
							m.error = v;
					} else if(sg == "u") {
						uint32_t v = r.u32();
						if(code == 5) m.replyTo = v;
					} else
						r.skip(sg.c_str());
				}
				m.body.assign(in.begin() + head, in.begin() + total);
				in.erase(in.begin(), in.begin() + total);
				if(m.type == 4) {
					if(onSignal) onSignal(m);
				} else if(wait && m.replyTo == wait && (m.type == 2 || m.type == 3)) {
					*reply = std::move(m);
					return true;
				}
			}
			int left = (int)(end - GetTickCount());
			if(left <= 0 || (stop && *stop)) return false;
			fd_set f;
			FD_ZERO(&f);
			FD_SET(s, &f);
			timeval tv = { 0, std::min(left, 250) * 1000 };
			if(select(s + 1, &f, 0, 0, &tv) > 0) {
				char b[8192];
				int n = recv(s, b, sizeof b, 0);
				if(n <= 0) {
					Close();
					return false;
				}
				in.insert(in.end(), b, b + n);
			}
		}
	}
};

// ---- BlueZ
struct Objects {
	std::string adapter, device, speedChar;
	bool deviceConnected = false;
};
static const char kSpeedUuid[] = "00002acd-0000-1000-8000-00805f9b34fb"; // Fitness Machine: Treadmill Data

// what BlueZ knows now: the adapter, the sensor (by address or name), and the sensor's speed characteristic once it is connected
static bool
Look(Bus &bus, State &st, Objects &o) {
	Msg m;
	if(!bus.Call("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", 0, &m, 8000)) return false;
	struct Dev {
		std::string path, addr, name;
		bool conn = false;
	};
	std::vector<Dev> devs;
	std::vector<std::string> chars;
	Rd r{ m.body.data(), 0, m.body.size() };
	uint32_t l1 = r.u32();
	r.al(8);
	size_t e1 = r.p + l1;
	while(r.ok && r.p < e1) {
		r.al(8);
		std::string path = r.str();
		uint32_t l2 = r.u32();
		r.al(8);
		size_t e2 = r.p + l2;
		while(r.ok && r.p < e2) {
			r.al(8);
			std::string iface = r.str();
			uint32_t l3 = r.u32();
			r.al(8);
			size_t e3 = r.p + l3;
			bool dev = iface == "org.bluez.Device1", chr = iface == "org.bluez.GattCharacteristic1";
			if(iface == "org.bluez.Adapter1" && o.adapter.empty()) o.adapter = path;
			if(dev) {
				devs.emplace_back();
				devs.back().path = path;
			}
			while(r.ok && r.p < e3) {
				r.al(8);
				std::string key = r.str(), sg = r.sig();
				if(sg == "s") {
					std::string v = r.str();
					if(dev && key == "Address") devs.back().addr = v;
					if(dev && (key == "Name" || (key == "Alias" && devs.back().name.empty()))) devs.back().name = v;
					if(chr && key == "UUID" && !strcasecmp(v.c_str(), kSpeedUuid)) chars.push_back(path);
				} else if(sg == "b") {
					uint32_t v = r.u32();
					if(dev && key == "Connected") devs.back().conn = v != 0;
				} else
					r.skip(sg.c_str());
			}
		}
	}
	if(!r.ok) return false;
	o.device.clear();
	o.speedChar.clear();
	o.deviceConnected = false;
	for(Dev &d : devs)
		if(st.address[0] ? !strcasecmp(d.addr.c_str(), st.address)
						 : (st.name[0] && !strncasecmp(d.name.c_str(), st.name, strlen(st.name)))) {
			o.device = d.path;
			o.deviceConnected = d.conn;
			break;
		}
	if(!o.device.empty())
		for(std::string &c : chars)
			if(!c.compare(0, o.device.size() + 1, o.device + "/")) o.speedChar = c;
	return true;
}
static void
Status(State &st, const char *t) {
	strncpy(st.status, t, sizeof st.status - 1);
}
static void
Wait(State &st, int ms) {
	for(int i = 0; i < ms / 100 && !st.stop; i++) Sleep(100);
}

// the thread: find the sensor, connect, listen; start over whenever something breaks
static void
Thread(State *arg) {
	State &st = *arg;
	Bus bus;
	bus.stop = &st.stop;
	Msg m;
	std::string device;
	while(!st.stop) {
		st.connected = false;
		bool lost = false;
		Objects o;
		std::string speedChar;
		if(!bus.Open()) {
			Status(st, "Sensor: no Bluetooth service");
			Wait(st, 3000);
			continue;
		}
		// 1. the sensor must be known to BlueZ: scan until it is
		bool scanning = false;
		while(!st.stop && Look(bus, st, o) && o.device.empty()) {
			if(o.adapter.empty()) {
				Status(st, "Sensor: no Bluetooth adapter");
				Wait(st, 3000);
				continue;
			}
			if(!scanning) {
				bus.Call("org.bluez", o.adapter, "org.bluez.Adapter1", "StartDiscovery", 0, &m, 5000);
				scanning = true;
			}
			Status(st, "Sensor: searching");
			bus.Pump(1500, 0, 0);
		}
		if(st.stop || o.device.empty()) {
			Wait(st, 1000);
			continue;
		}
		if(scanning) bus.Call("org.bluez", o.adapter, "org.bluez.Adapter1", "StopDiscovery", 0, &m, 5000);
		// 2. connect and wait for its services
		Status(st, "Sensor: connecting");
		if(!o.deviceConnected && !bus.Call("org.bluez", o.device, "org.bluez.Device1", "Connect", 0, &m, 30000)) {
			// a sensor BlueZ remembers but cannot reach (asleep, out of range): scan again so that it is seen when it wakes
			bus.Call("org.bluez", o.adapter, "org.bluez.Adapter1", "StartDiscovery", 0, &m, 5000);
			Status(st, "Sensor: not reachable, searching");
			bus.Pump(5000, 0, 0);
			continue;
		}
		for(int i = 0; i < 40 && !st.stop && Look(bus, st, o) && !o.device.empty() && o.speedChar.empty(); i++) bus.Pump(500, 0, 0);
		if(o.speedChar.empty()) {
			Status(st, "Sensor: no speed service on it");
			Wait(st, 3000);
			continue;
		}
		// 3. listen
		device = o.device;
		speedChar = o.speedChar;
		bus.onSignal = [&](const Msg &g) {
			if(g.member != "PropertiesChanged") return;
			Rd r{ g.body.data(), 0, g.body.size() };
			std::string iface = r.str();
			uint32_t l = r.u32();
			r.al(8);
			size_t e = r.p + l;
			while(r.ok && r.p < e) {
				r.al(8);
				std::string key = r.str(), sg = r.sig();
				if(sg == "ay" && key == "Value" && g.path == speedChar) {
					uint32_t n = r.u32();
					if(!r.ok || r.p + n > r.n) return;
					const uint8_t *d = r.b + r.p;
					r.p += n;
					if(n < 2) continue;
					unsigned flags = d[0] | d[1] << 8;
					size_t q = 2; // Treadmill Data: flags, then the fields the flags announce
					if(!(flags & 1) && q + 2 <= n) {
						st.kmh = (d[q] | d[q + 1] << 8) / 100.0f;
						q += 2;
						st.lastData = GetTickCount();
					}
					if(flags & 2) q += 2;
					if(flags & 4) q += 3;
					if((flags & 8) && q + 2 <= n) st.incline = (int16_t)(d[q] | d[q + 1] << 8) / 10.0f;
				} else if(sg == "b") {
					uint32_t v = r.u32();
					if(key == "Connected" && g.path == o.device && !v) lost = true;
				} else
					r.skip(sg.c_str());
			}
		};
		std::string rule
			= "type='signal',sender='org.bluez',interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path_namespace='"
			+ o.device + "'";
		if(!bus.Call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "AddMatch", rule.c_str(), &m, 3000)
			|| !bus.Call("org.bluez", speedChar, "org.bluez.GattCharacteristic1", "StartNotify", 0, &m, 10000)) {
			bus.onSignal = nullptr;
			Status(st, "Sensor: cannot subscribe");
			Wait(st, 3000);
			continue;
		}
		st.connected = true;
		Status(st, "Sensor connected");
		DWORD check = GetTickCount();
		while(!st.stop && !lost && bus.s != INVALID_SOCKET) {
			bus.Pump(1000, 0, 0);
			if(GetTickCount() - check > 10000 && bus.s != INVALID_SOCKET) {
				check = GetTickCount();
				if(!Look(bus, st, o) || !o.deviceConnected) lost = true;
			}
		}
		bus.onSignal = nullptr;
		st.connected = false;
		st.kmh = 0;
		if(!st.stop) Status(st, "Sensor: connection lost");
	}
	st.stop = false; // on the way out: let go of the sensor, or BlueZ keeps it awake
	if(!device.empty() && (bus.s != INVALID_SOCKET || bus.Open()))
		bus.Call("org.bluez", device, "org.bluez.Device1", "Disconnect", 0, &m, 3000);
	bus.Close();
	st.connected = false;
}

} // namespace runn

static runn::State gSensor; // shared with the sensor thread for the program's whole life

int
main(int argc, char **argv) {
	float fake = -1;
	int port = 0, out = 1;
	for(int i = 1; i + 1 < argc; i += 2) {
		if(!strcmp(argv[i], "--address"))
			strncpy(gSensor.address, argv[i + 1], sizeof gSensor.address - 1);
		else if(!strcmp(argv[i], "--name"))
			strncpy(gSensor.name, argv[i + 1], sizeof gSensor.name - 1);
		else if(!strcmp(argv[i], "--port"))
			port = atoi(argv[i + 1]);
		else if(!strcmp(argv[i], "--fake"))
			fake = (float)atof(argv[i + 1]);
		else {
			fprintf(stderr, "usage: treadmill_sensor [--port N] [--address AA:BB:CC:DD:EE:FF] [--name Runn] [--fake KMH]\n");
			return 2;
		}
	}
	signal(SIGPIPE, SIG_IGN);
	if(port) {
		sockaddr_in a = {};
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		out = socket(AF_INET, SOCK_STREAM, 0);
		if(connect(out, (sockaddr *)&a, sizeof a)) return 1;
	}
	std::thread t;
	if(fake < 0) t = std::thread(runn::Thread, &gSensor);
	for(;;) { // ends when nobody reads any more: the game has gone
		bool fresh = GetTickCount() - gSensor.lastData < 4000;
		char l[200];
		int n = fake >= 0 ? snprintf(l, sizeof l, "RUNN1 %.2f 0.0 1 Simulated speed\n", fake)
						  : snprintf(l, sizeof l, "RUNN1 %.2f %.1f %d %s\n", gSensor.connected && fresh ? gSensor.kmh.load() : 0.0f,
								gSensor.incline.load(), (int)gSensor.connected, gSensor.status);
		if(write(out, l, n) != n) {
			gSensor.stop = true;
			if(t.joinable()) t.join();
			return 0;
		}
		Sleep(200);
	}
}
