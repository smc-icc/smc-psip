#include "stdafx.h"
#include "Cli.h"
#include "const.h"
#include "mainDlg.h"
#include "Calls.h"
#include "settings.h"


static volatile LONG g_cliStop = 0;
static HANDLE g_cliThread = NULL;

static CStringA Utf8(const CString& s)
{
	if (s.IsEmpty()) {
		return CStringA();
	}
	int n = WideCharToMultiByte(CP_UTF8, 0, s, s.GetLength(), NULL, 0, NULL, NULL);
	CStringA out;
	char* buf = out.GetBuffer(n);
	WideCharToMultiByte(CP_UTF8, 0, s, s.GetLength(), buf, n, NULL, NULL);
	out.ReleaseBuffer(n);
	return out;
}

static CString FromUtf8(const CStringA& s)
{
	if (s.IsEmpty()) {
		return CString();
	}
	int n = MultiByteToWideChar(CP_UTF8, 0, s, s.GetLength(), NULL, 0);
	CString out;
	wchar_t* buf = out.GetBuffer(n);
	MultiByteToWideChar(CP_UTF8, 0, s, s.GetLength(), buf, n);
	out.ReleaseBuffer(n);
	return out;
}

static CStringA JsonEsc(const CString& s)
{
	CStringA u = Utf8(s);
	CStringA o;
	o.Preallocate(u.GetLength() + 8);
	for (int i = 0; i < u.GetLength(); i++) {
		unsigned char c = (unsigned char)u[i];
		switch (c) {
		case '\\': o += "\\\\"; break;
		case '"': o += "\\\""; break;
		case '\n': o += "\\n"; break;
		case '\r': o += "\\r"; break;
		case '\t': o += "\\t"; break;
		default:
			if (c < 0x20) {
				CStringA hex;
				hex.Format("\\u%04x", c);
				o += hex;
			}
			else {
				o += (char)c;
			}
		}
	}
	return o;
}

static CStringA JsonOk(const CString& cmd, const CStringA& data)
{
	CStringA s;
	s.Format("{\"ok\":true,\"command\":\"%s\",\"data\":%s}\n",
		(LPCSTR)JsonEsc(cmd), data.IsEmpty() ? "null" : (LPCSTR)data);
	return s;
}

static CStringA JsonErr(const CString& cmd, const char* error, const CString& message)
{
	CStringA s;
	s.Format("{\"ok\":false,\"command\":\"%s\",\"error\":\"%s\",\"message\":\"%s\"}\n",
		(LPCSTR)JsonEsc(cmd), error, (LPCSTR)JsonEsc(message));
	return s;
}

static const char* kHelp =
	"smc-psip cli - control a running smc-psip window. Prints one JSON object.\n"
	"\n"
	"Usage:\n"
	"  smc-psip.exe cli <command> [options]\n"
	"  smc-psip.exe --cli <command> [options]\n"
	"\n"
	"Local (no GUI needed):\n"
	"  help | --help     this text (plain)\n"
	"  schema            machine-readable command list (JSON)\n"
	"  version           program version\n"
	"\n"
	"Need a running smc-psip.exe:\n"
	"  ping              process is up\n"
	"  status            counts and listen / mic-broadcast\n"
	"  list [--type agent|call] [--number N]\n"
	"  start             queue outbound + register agents (same as Start)\n"
	"  stop              stop outbound and hang up\n"
	"  add-agent --number N --password P --domain H [--user U] [--port 5060]\n"
	"            [--count 1] [--reg-timeout 3600] [--auto-answer]\n"
	"  add-call  --number N --password P --domain H --called C [--user U]\n"
	"            [--port 5060] [--count 1] [--duration 300] [--reg-timeout 3600]\n"
	"            [--dtmf D] [--dtmf-interval 0] [--inc-number] [--inc-called]\n"
	"  import --file path.csv\n"
	"  delete --number N | --all\n"
	"  record --number N --mode both|local|remote|off\n"
	"  listen --number N\n"
	"  mic-broadcast --on | --off\n"
	"  exit              close the GUI\n"
	"\n"
	"Exit codes: 0 ok, 1 command failed, 2 not running, 3 bad arguments.\n";

static const char* kSchema =
	"{\"ok\":true,\"command\":\"schema\",\"data\":{"
	"\"pipe\":\"\\\\\\\\.\\\\pipe\\\\smc-psip-cli\","
	"\"version\":\"" _GLOBAL_VERSION "\","
	"\"output\":\"json\","
	"\"commands\":["
	"{\"name\":\"help\",\"local\":true},"
	"{\"name\":\"schema\",\"local\":true},"
	"{\"name\":\"version\",\"local\":true},"
	"{\"name\":\"ping\"},"
	"{\"name\":\"status\"},"
	"{\"name\":\"list\",\"args\":[\"--type agent|call\",\"--number\"]},"
	"{\"name\":\"start\"},"
	"{\"name\":\"stop\"},"
	"{\"name\":\"add-agent\",\"args\":[\"--number\",\"--user\",\"--password\",\"--domain\",\"--port\",\"--count\",\"--reg-timeout\",\"--auto-answer\"]},"
	"{\"name\":\"add-call\",\"args\":[\"--number\",\"--user\",\"--password\",\"--domain\",\"--called\",\"--port\",\"--count\",\"--duration\",\"--reg-timeout\",\"--dtmf\",\"--dtmf-interval\",\"--inc-number\",\"--inc-called\"]},"
	"{\"name\":\"import\",\"args\":[\"--file\"]},"
	"{\"name\":\"delete\",\"args\":[\"--number\",\"--all\"]},"
	"{\"name\":\"record\",\"args\":[\"--number\",\"--mode both|local|remote|off\"]},"
	"{\"name\":\"listen\",\"args\":[\"--number\"]},"
	"{\"name\":\"mic-broadcast\",\"args\":[\"--on\",\"--off\"]},"
	"{\"name\":\"exit\"}"
	"]}}\n";

struct CliArgs {
	CString cmd;
	CString number, user, password, domain, called, dtmf, file, type, mode;
	int port;
	int count;
	int duration;
	int regTimeout;
	int dtmfInterval;
	bool autoAnswer;
	bool incNumber;
	bool incCalled;
	bool all;
	bool on;
	bool off;
	bool bad;
	CString badMessage;
	CliArgs()
		: port(5060), count(1), duration(300), regTimeout(3600), dtmfInterval(0)
		, autoAnswer(false), incNumber(false), incCalled(false), all(false)
		, on(false), off(false), bad(false) {}
};

static bool Eq(const CString& a, LPCTSTR b)
{
	return a.CompareNoCase(b) == 0;
}

static bool ParseArgs(const CString& cmdline, CliArgs& a)
{
	int argc = 0;
	LPWSTR* argv = CommandLineToArgvW(CString(_T("x ")) + cmdline, &argc);
	if (!argv) {
		a.bad = true;
		a.badMessage = _T("failed to parse command line");
		return false;
	}
	int i = 1;
	if (i < argc && (Eq(argv[i], _T("cli")) || Eq(argv[i], _T("--cli")) || Eq(argv[i], _T("/cli")))) {
		i++;
	}
	if (i < argc && (Eq(argv[i], _T("--help")) || Eq(argv[i], _T("-h")) || Eq(argv[i], _T("/?")) || Eq(argv[i], _T("help")))) {
		a.cmd = _T("help");
		LocalFree(argv);
		return true;
	}
	if (i >= argc) {
		a.cmd = _T("help");
		LocalFree(argv);
		return true;
	}
	a.cmd = argv[i++];
	a.cmd.MakeLower();
	for (; i < argc; i++) {
		CString k = argv[i];
		CString v;
		if (i + 1 < argc && argv[i + 1][0] != _T('-')) {
			v = argv[i + 1];
		}
		if (Eq(k, _T("--number")) || Eq(k, _T("-n"))) { a.number = v; i++; }
		else if (Eq(k, _T("--user")) || Eq(k, _T("-u"))) { a.user = v; i++; }
		else if (Eq(k, _T("--password")) || Eq(k, _T("--passwd")) || Eq(k, _T("-p"))) { a.password = v; i++; }
		else if (Eq(k, _T("--domain")) || Eq(k, _T("--url")) || Eq(k, _T("-d"))) { a.domain = v; i++; }
		else if (Eq(k, _T("--called"))) { a.called = v; i++; }
		else if (Eq(k, _T("--dtmf"))) { a.dtmf = v; i++; }
		else if (Eq(k, _T("--file")) || Eq(k, _T("-f"))) { a.file = v; i++; }
		else if (Eq(k, _T("--type"))) { a.type = v; i++; }
		else if (Eq(k, _T("--mode"))) { a.mode = v; i++; }
		else if (Eq(k, _T("--port"))) { a.port = _ttoi(v); i++; }
		else if (Eq(k, _T("--count"))) { a.count = _ttoi(v); i++; }
		else if (Eq(k, _T("--duration"))) { a.duration = _ttoi(v); i++; }
		else if (Eq(k, _T("--reg-timeout"))) { a.regTimeout = _ttoi(v); i++; }
		else if (Eq(k, _T("--dtmf-interval"))) { a.dtmfInterval = _ttoi(v); i++; }
		else if (Eq(k, _T("--auto-answer"))) { a.autoAnswer = true; }
		else if (Eq(k, _T("--inc-number"))) { a.incNumber = true; }
		else if (Eq(k, _T("--inc-called"))) { a.incCalled = true; }
		else if (Eq(k, _T("--all"))) { a.all = true; }
		else if (Eq(k, _T("--on"))) { a.on = true; }
		else if (Eq(k, _T("--off"))) { a.off = true; }
		else {
			a.bad = true;
			a.badMessage.Format(_T("unknown option: %s"), (LPCTSTR)k);
			LocalFree(argv);
			return false;
		}
	}
	LocalFree(argv);
	if (a.user.IsEmpty()) {
		a.user = a.number;
	}
	if (a.count < 1) {
		a.count = 1;
	}
	return true;
}

static void PrintRaw(const char* s)
{
	if (!s || !s[0]) {
		return;
	}
	DWORD n = (DWORD)strlen(s);
	DWORD written = 0;
	HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD type = (hout && hout != INVALID_HANDLE_VALUE) ? GetFileType(hout) : FILE_TYPE_UNKNOWN;
	if (type == FILE_TYPE_PIPE || type == FILE_TYPE_DISK) {
		WriteFile(hout, s, n, &written, NULL);
		return;
	}
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		HANDLE con = CreateFile(_T("CONOUT$"), GENERIC_WRITE, FILE_SHARE_WRITE,
			NULL, OPEN_EXISTING, 0, NULL);
		if (con != INVALID_HANDLE_VALUE) {
			WriteFile(con, s, n, &written, NULL);
			CloseHandle(con);
		}
		SetConsoleOutputCP(CP_UTF8);
		return;
	}
}

static void PrintHelp()
{
	PrintRaw(kHelp);
}

static const char* CallStateName(const Call& c)
{
	if (c.callid != PJSUA_INVALID_ID) {
		switch (c.callStatus) {
		case PJSIP_INV_STATE_CALLING: return "calling";
		case PJSIP_INV_STATE_INCOMING: return "incoming";
		case PJSIP_INV_STATE_EARLY: return "early";
		case PJSIP_INV_STATE_CONNECTING: return "connecting";
		case PJSIP_INV_STATE_CONFIRMED: return "confirmed";
		case PJSIP_INV_STATE_DISCONNECTED: return "disconnected";
		default: break;
		}
	}
	if (c.regCode == 200) {
		return "registered";
	}
	if (c.regCode > 0) {
		return "reg_failed";
	}
	return "unregistered";
}

static const char* RecordModeName(int mode)
{
	switch (mode) {
	case RECORD_MODE_BOTH: return "both";
	case RECORD_MODE_LOCAL: return "local";
	case RECORD_MODE_REMOTE: return "remote";
	default: return "off";
	}
}

static int ParseRecordMode(const CString& mode)
{
	if (Eq(mode, _T("both"))) return RECORD_MODE_BOTH;
	if (Eq(mode, _T("local"))) return RECORD_MODE_LOCAL;
	if (Eq(mode, _T("remote"))) return RECORD_MODE_REMOTE;
	if (Eq(mode, _T("off")) || Eq(mode, _T("none"))) return RECORD_MODE_OFF;
	return -99;
}

static CStringA CallToJson(const Call& c)
{
	CStringA s;
	s.Format(
		"{\"number\":\"%s\",\"name\":\"%s\",\"password\":\"%s\",\"domain\":\"%s\","
		"\"port\":%d,\"called\":\"%s\",\"dtmf\":\"%s\",\"dtmfInterval\":%d,"
		"\"type\":\"%s\",\"duration\":%d,\"regTimeout\":%d,\"autoAnswer\":%s,"
		"\"regCode\":%d,\"state\":\"%s\",\"callStatus\":%d,\"recordMode\":\"%s\","
		"\"listening\":%s,\"queued\":%s}",
		(LPCSTR)JsonEsc(c.number),
		(LPCSTR)JsonEsc(c.name),
		(LPCSTR)JsonEsc(c.passwd),
		(LPCSTR)JsonEsc(c.domain),
		c.port,
		(LPCSTR)JsonEsc(c.called),
		(LPCSTR)JsonEsc(c.dtmf),
		c.dtmfduration,
		c.type == EU_CALL_SIPAGENT ? "agent" : "call",
		c.callduration,
		c.regtimeout,
		c.autoanswer ? "true" : "false",
		c.regCode,
		CallStateName(c),
		c.callStatus,
		RecordModeName(c.recordMode),
		c.listening ? "true" : "false",
		c.queued ? "true" : "false");
	return s;
}

static CString IncNum(CString n)
{
	CString o;
	o.Format(_T("%d"), _ttoi(n) + 1);
	return o;
}

static CStringA DoList(Calls* calls, const CliArgs& a)
{
	int wantType = -1;
	if (!a.type.IsEmpty()) {
		if (Eq(a.type, _T("agent"))) wantType = EU_CALL_SIPAGENT;
		else if (Eq(a.type, _T("call")) || Eq(a.type, _T("outbound"))) wantType = EU_CALL_CALLOUT;
		else return JsonErr(a.cmd, "bad_args", _T("--type must be agent or call"));
	}
	CStringA arr = "[";
	int n = 0;
	CallsMap& m = calls->GetCallMap();
	for (CallsMapIt it = m.begin(); it != m.end(); ++it) {
		const Call& c = it->second;
		if (wantType >= 0 && c.type != wantType) {
			continue;
		}
		if (!a.number.IsEmpty() && c.number != a.number) {
			continue;
		}
		if (n++) {
			arr += ",";
		}
		arr += CallToJson(c);
	}
	arr += "]";
	return JsonOk(a.cmd, arr);
}

static CStringA DoStatus(Calls* calls)
{
	int total = 0, agents = 0, outbound = 0;
	int registered = 0, unregistered = 0;
	int calling = 0, incoming = 0, early = 0, connecting = 0, confirmed = 0;
	CString listen;
	CallsMap& m = calls->GetCallMap();
	for (CallsMapIt it = m.begin(); it != m.end(); ++it) {
		const Call& c = it->second;
		total++;
		if (c.type == EU_CALL_SIPAGENT) agents++;
		else outbound++;
		if (c.listening) {
			listen = c.number;
		}
		if (c.callid != PJSUA_INVALID_ID) {
			switch (c.callStatus) {
			case PJSIP_INV_STATE_CALLING: calling++; break;
			case PJSIP_INV_STATE_INCOMING: incoming++; break;
			case PJSIP_INV_STATE_EARLY: early++; break;
			case PJSIP_INV_STATE_CONNECTING: connecting++; break;
			case PJSIP_INV_STATE_CONFIRMED: confirmed++; break;
			default: break;
			}
		}
		if (c.regCode == 200) registered++;
		else unregistered++;
	}
	CStringA data;
	data.Format(
		"{\"version\":\"%s\",\"running\":true,\"total\":%d,\"agents\":%d,\"outbound\":%d,"
		"\"registered\":%d,\"unregistered\":%d,\"calling\":%d,\"incoming\":%d,"
		"\"early\":%d,\"connecting\":%d,\"confirmed\":%d,"
		"\"listen\":\"%s\",\"micBroadcast\":%s}",
		_GLOBAL_VERSION, total, agents, outbound, registered, unregistered,
		calling, incoming, early, connecting, confirmed,
		(LPCSTR)JsonEsc(listen),
		accountSettings.micBroadcast ? "true" : "false");
	return JsonOk(_T("status"), data);
}

static CStringA DoAdd(Calls* calls, CliArgs& a, int type)
{
	if (a.number.IsEmpty() || a.password.IsEmpty() || a.domain.IsEmpty()) {
		return JsonErr(a.cmd, "bad_args", _T("--number --password --domain are required"));
	}
	if (type == EU_CALL_CALLOUT && a.called.IsEmpty()) {
		return JsonErr(a.cmd, "bad_args", _T("--called is required for add-call"));
	}
	int added = 0, skipped = 0;
	CString number = a.number;
	CString user = a.user;
	CString called = a.called;
	for (int i = 0; i < a.count; i++) {
		if (calls->Add(number, user, a.password, a.domain, called, a.dtmf,
			type, a.port, type == EU_CALL_CALLOUT ? a.duration : 0,
			a.regTimeout, a.dtmfInterval, a.autoAnswer ? 1 : 0)) {
			added++;
		}
		else {
			skipped++;
		}
		if (type == EU_CALL_SIPAGENT || a.incNumber) {
			number = IncNum(number);
			user = IncNum(user);
		}
		if (type == EU_CALL_CALLOUT && a.incCalled) {
			called = IncNum(called);
		}
	}
	if (mainDlg) {
		mainDlg->PJAccountAdd();
	}
	CStringA data;
	data.Format("{\"added\":%d,\"skipped\":%d}", added, skipped);
	return JsonOk(a.cmd, data);
}

CStringA CliExecute(const CString& cmdline)
{
	CliArgs a;
	if (!ParseArgs(cmdline, a)) {
		return JsonErr(a.cmd.IsEmpty() ? _T("cli") : a.cmd, "bad_args", a.badMessage);
	}
	if (a.cmd == _T("help")) {
		return JsonOk(_T("help"), CStringA("\"") + JsonEsc(CString(kHelp)) + "\"");
	}
	if (a.cmd == _T("schema")) {
		return kSchema;
	}
	if (a.cmd == _T("version")) {
		CStringA data;
		data.Format("{\"version\":\"%s\"}", _GLOBAL_VERSION);
		return JsonOk(_T("version"), data);
	}
	if (!mainDlg || !mainDlg->GetSafeHwnd() || !pj_ready) {
		return JsonErr(a.cmd, "not_ready", _T("SIP stack is not ready"));
	}
	Calls* calls = mainDlg->GetCalls();
	if (!calls && a.cmd != _T("ping") && a.cmd != _T("exit")) {
		return JsonErr(a.cmd, "not_ready", _T("call list is not ready"));
	}
	if (a.cmd == _T("ping")) {
		return JsonOk(_T("ping"), "{\"running\":true}");
	}
	if (a.cmd == _T("status")) {
		return DoStatus(calls);
	}
	if (a.cmd == _T("list")) {
		return DoList(calls, a);
	}
	if (a.cmd == _T("start")) {
		mainDlg->OnBnClickedStart();
		return JsonOk(_T("start"), "{\"started\":true}");
	}
	if (a.cmd == _T("stop")) {
		mainDlg->OnBnClickedStop();
		return JsonOk(_T("stop"), "{\"stopped\":true}");
	}
	if (a.cmd == _T("add-agent")) {
		return DoAdd(calls, a, EU_CALL_SIPAGENT);
	}
	if (a.cmd == _T("add-call")) {
		return DoAdd(calls, a, EU_CALL_CALLOUT);
	}
	if (a.cmd == _T("import")) {
		if (a.file.IsEmpty()) {
			return JsonErr(a.cmd, "bad_args", _T("--file is required"));
		}
		CString err;
		int added = 0, skipped = 0;
		if (!calls->ImportFromFile(a.file, err, &added, &skipped)) {
			return JsonErr(a.cmd, "import_failed", err);
		}
		if (mainDlg) {
			mainDlg->PJAccountAdd();
		}
		CStringA data;
		data.Format("{\"added\":%d,\"skipped\":%d}", added, skipped);
		return JsonOk(a.cmd, data);
	}
	if (a.cmd == _T("delete")) {
		if (a.all) {
			int n = calls->DeleteAll();
			CStringA data;
			data.Format("{\"deleted\":%d}", n);
			return JsonOk(a.cmd, data);
		}
		if (a.number.IsEmpty()) {
			return JsonErr(a.cmd, "bad_args", _T("--number or --all is required"));
		}
		if (!calls->DeleteByNumber(a.number)) {
			return JsonErr(a.cmd, "not_found", _T("number not in list"));
		}
		return JsonOk(a.cmd, "{\"deleted\":1}");
	}
	if (a.cmd == _T("record")) {
		int mode = ParseRecordMode(a.mode);
		if (a.number.IsEmpty() || mode == -99) {
			return JsonErr(a.cmd, "bad_args", _T("--number and --mode both|local|remote|off required"));
		}
		if (!calls->SetRecordModeForNumber(a.number, mode)) {
			return JsonErr(a.cmd, "not_found", _T("number not in list"));
		}
		CStringA data;
		data.Format("{\"number\":\"%s\",\"recordMode\":\"%s\"}",
			(LPCSTR)JsonEsc(a.number), RecordModeName(mode));
		return JsonOk(a.cmd, data);
	}
	if (a.cmd == _T("listen")) {
		if (a.number.IsEmpty()) {
			return JsonErr(a.cmd, "bad_args", _T("--number is required"));
		}
		Call* p = calls->FindByNumber(a.number);
		if (!p) {
			return JsonErr(a.cmd, "not_found", _T("number not in list"));
		}
		calls->SetListenCall(p);
		return JsonOk(a.cmd, CStringA("{\"number\":\"") + JsonEsc(a.number) + "\"}");
	}
	if (a.cmd == _T("mic-broadcast")) {
		if (a.on == a.off) {
			return JsonErr(a.cmd, "bad_args", _T("use --on or --off"));
		}
		mainDlg->ApplyMicBroadcast(a.on);
		return JsonOk(a.cmd, a.on ? "{\"micBroadcast\":true}" : "{\"micBroadcast\":false}");
	}
	if (a.cmd == _T("exit")) {
		mainDlg->PostMessage(WM_CLOSE);
		return JsonOk(_T("exit"), "{\"closing\":true}");
	}
	return JsonErr(a.cmd, "unknown_command", _T("unknown command; try: smc-psip.exe cli help"));
}

bool CliIsCommandLine(LPCTSTR cmd)
{
	if (!cmd || !cmd[0]) {
		return false;
	}
	CString s(cmd);
	s.Trim();
	if (s.IsEmpty()) {
		return false;
	}
	if (Eq(s, _T("--help")) || Eq(s, _T("-h")) || Eq(s, _T("/?")) || Eq(s, _T("help"))) {
		return true;
	}
	return Eq(s, _T("cli")) || Eq(s, _T("--cli")) || Eq(s, _T("/cli"))
		|| s.Left(4).CompareNoCase(_T("cli ")) == 0
		|| s.Left(6).CompareNoCase(_T("--cli ")) == 0
		|| s.Left(5).CompareNoCase(_T("/cli ")) == 0;
}

static int LocalCli(const CString& cmdline)
{
	CliArgs a;
	if (!ParseArgs(cmdline, a) && a.cmd != _T("help")) {
		PrintRaw(JsonErr(a.cmd.IsEmpty() ? _T("cli") : a.cmd, "bad_args", a.badMessage));
		return 3;
	}
	if (a.cmd == _T("help")) {
		PrintHelp();
		return 0;
	}
	if (a.cmd == _T("schema")) {
		PrintRaw(kSchema);
		return 0;
	}
	if (a.cmd == _T("version")) {
		PrintRaw(JsonOk(_T("version"), CStringA("{\"version\":\"") + _GLOBAL_VERSION + "\"}"));
		return 0;
	}
	return -1;
}

static bool WriteChunk(HANDLE h, const void* p, DWORD n)
{
	const char* b = (const char*)p;
	while (n) {
		DWORD w = 0;
		if (!WriteFile(h, b, n, &w, NULL) || w == 0) {
			return false;
		}
		b += w;
		n -= w;
	}
	return true;
}

static bool ReadChunk(HANDLE h, void* p, DWORD n)
{
	char* b = (char*)p;
	while (n) {
		DWORD r = 0;
		if (!ReadFile(h, b, n, &r, NULL) || r == 0) {
			return false;
		}
		b += r;
		n -= r;
	}
	return true;
}

static bool WriteMsg(HANDLE h, const CStringA& s)
{
	DWORD len = (DWORD)s.GetLength();
	return WriteChunk(h, &len, 4) && (len == 0 || WriteChunk(h, (LPCSTR)s, len));
}

static bool ReadMsg(HANDLE h, CStringA& s)
{
	DWORD len = 0;
	if (!ReadChunk(h, &len, 4) || len > (1 << 20)) {
		return false;
	}
	s.Empty();
	if (len == 0) {
		return true;
	}
	char* buf = s.GetBuffer(len);
	bool ok = ReadChunk(h, buf, len);
	s.ReleaseBuffer(ok ? (int)len : 0);
	return ok;
}

static int SendToPipe(const CString& cmdline)
{
	HANDLE pipe = CreateFile(SMC_PSIP_CLI_PIPE, GENERIC_READ | GENERIC_WRITE,
		0, NULL, OPEN_EXISTING, 0, NULL);
	if (pipe == INVALID_HANDLE_VALUE) {
		PrintRaw(JsonErr(_T("cli"), "not_running",
			_T("smc-psip is not running; start the GUI first")));
		return 2;
	}
	if (!WriteMsg(pipe, Utf8(cmdline))) {
		CloseHandle(pipe);
		PrintRaw(JsonErr(_T("cli"), "pipe_write", _T("failed to send command")));
		return 1;
	}
	CStringA resp;
	if (!ReadMsg(pipe, resp) || resp.IsEmpty()) {
		CloseHandle(pipe);
		PrintRaw(JsonErr(_T("cli"), "empty_response", _T("no reply from GUI")));
		return 1;
	}
	CloseHandle(pipe);
	PrintRaw(resp);
	if (resp.Find("\"ok\":true") >= 0) {
		return 0;
	}
	if (resp.Find("\"error\":\"not_ready\"") >= 0) {
		return 2;
	}
	if (resp.Find("\"error\":\"bad_args\"") >= 0 || resp.Find("\"error\":\"unknown_command\"") >= 0) {
		return 3;
	}
	return 1;
}

int CliClientMain(LPCTSTR cmd)
{
	CString cmdline(cmd);
	int local = LocalCli(cmdline);
	if (local >= 0) {
		return local;
	}
	return SendToPipe(cmdline);
}

static DWORD WINAPI CliServerThread(LPVOID)
{
	while (InterlockedCompareExchange(&g_cliStop, 0, 0) == 0) {
		HANDLE pipe = CreateNamedPipe(SMC_PSIP_CLI_PIPE,
			PIPE_ACCESS_DUPLEX,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
			PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 200, NULL);
		if (pipe == INVALID_HANDLE_VALUE) {
			Sleep(200);
			continue;
		}
		BOOL connected = ConnectNamedPipe(pipe, NULL) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
		if (InterlockedCompareExchange(&g_cliStop, 0, 0) != 0) {
			CloseHandle(pipe);
			break;
		}
		if (!connected) {
			CloseHandle(pipe);
			continue;
		}
		CStringA req;
		if (ReadMsg(pipe, req) && !req.IsEmpty() && mainDlg && mainDlg->GetSafeHwnd()) {
			CliJob job;
			job.request = FromUtf8(req);
			mainDlg->SendMessage(UM_CLI_REQUEST, 0, (LPARAM)&job);
			CStringA resp = job.response.IsEmpty()
				? CStringA("{\"ok\":false,\"error\":\"not_ready\"}\n")
				: job.response;
			WriteMsg(pipe, resp);
		}
		FlushFileBuffers(pipe);
		DisconnectNamedPipe(pipe);
		CloseHandle(pipe);
	}
	return 0;
}

void CliServerStart()
{
	if (g_cliThread) {
		return;
	}
	InterlockedExchange(&g_cliStop, 0);
	g_cliThread = CreateThread(NULL, 0, CliServerThread, NULL, 0, NULL);
}

void CliServerStop()
{
	InterlockedExchange(&g_cliStop, 1);
	HANDLE poke = CreateFile(SMC_PSIP_CLI_PIPE, GENERIC_READ | GENERIC_WRITE,
		0, NULL, OPEN_EXISTING, 0, NULL);
	if (poke != INVALID_HANDLE_VALUE) {
		CloseHandle(poke);
	}
	if (g_cliThread) {
		WaitForSingleObject(g_cliThread, 3000);
		CloseHandle(g_cliThread);
		g_cliThread = NULL;
	}
}
