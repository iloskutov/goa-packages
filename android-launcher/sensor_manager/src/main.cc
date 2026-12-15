/*
 * \brief  sensor_manager: Android's sensor manager for the phone's daemons
 * \date   2026-12-15
 *
 * Serves the AIDL interface android.frameworks.sensorservice.ISensorManager
 * (version 1) as an Android_binder service, which on Android lives in
 * system_server. The vendor's libsensorndkbridge, e.g. in gpsd, waits for
 * it. Its sensor list is empty, and the default sensor of every type does
 * not exist.
 *
 * With '+ sensor_hal' in the config, it is a client of the sensor HAL
 * (android.hardware.sensors.ISensors/default): it logs the HAL's sensors,
 * hands the HAL its event queue, activates the accelerometer and reports
 * its latest value as report 'motion' (the channel of the same name):
 *
 *   motion
 *   + accelerometer | x: -0.15 | y: 0.31 | z: 9.70      m/s^2
 *
 * The event queue and the wake-lock queue are fast message queues (FMQ)
 * of libfmq in dataspaces of their own, passed as file descriptors. The
 * HAL wakes their readers by a futex on a word in the queue, which reaches
 * no other component: the queue is polled.
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <base/attached_ram_dataspace.h>
#include <base/attached_rom_dataspace.h>
#include <os/reporter.h>
#include <base/heap.h>
#include <base/session_object.h>
#include <libc/component.h>
#include <root/component.h>
#include <timer_session/connection.h>

#include <stdio.h>

#include <android_binder/client.h>
#include <android_binder/parcel.h>
#include <android_binder/ring.h>
#include <android_binder_session/android_binder_session.h>

namespace Sensor_manager {

	using namespace Genode;

	struct Session_component;
	struct Root;
	struct Sensor_hal;
	struct Main;

	/* the methods of ISensorManager in declaration order */
	enum Code : uint32_t {
		CREATE_ASHMEM_DIRECT_CHANNEL = 1, CREATE_EVENT_QUEUE,
		CREATE_GRALLOC_DIRECT_CHANNEL, GET_DEFAULT_SENSOR, GET_SENSOR_LIST };

	enum { RESULT_NOT_EXIST = 1 };   /* ISensorManager's service-specific error */

	static char const *name(uint32_t code)
	{
		switch (code) {
		case CREATE_ASHMEM_DIRECT_CHANNEL:  return "createAshmemDirectChannel";
		case CREATE_EVENT_QUEUE:            return "createEventQueue";
		case CREATE_GRALLOC_DIRECT_CHANNEL: return "createGrallocDirectChannel";
		case GET_DEFAULT_SENSOR:            return "getDefaultSensor";
		case GET_SENSOR_LIST:               return "getSensorList";
		}
		return "unknown";
	}
}


struct Sensor_manager::Session_component
:
	Session_object<Android_binder_session::Session>
{
	Env &_env;

	Accounted_ram_allocator _ram { _env.ram(), _ram_quota_guard(), _cap_quota_guard() };

	/* transaction area, then the callback ring that no call uses yet */
	Attached_ram_dataspace _ds { _ram, _env.rm(), TXN_SIZE + RING_SIZE };

	unsigned _calls[GET_SENSOR_LIST + 1] { };

	Session_component(Env &env, Resources const &resources, Label const &label)
	:
		Session_object(env.ep(), resources, label), _env(env)
	{
		Android_binder::Ring(_ds.local_addr<uint8_t>() + TXN_SIZE, RING_SIZE).init();
	}

	/* the reply of 'code', status and results */
	binder_status_t _reply(uint32_t code, AParcel *out)
	{
		auto status = [&] (AStatus *s) {
			binder_status_t const r = AParcel_writeStatusHeader(out, s);
			AStatus_delete(s);
			return r;
		};

		switch (code) {

		case GET_SENSOR_LIST:
		{
			binder_status_t const r = status(AStatus_newOk());
			if (r != STATUS_OK) return r;
			return AParcel_writeParcelableArray(out, nullptr, 0, nullptr);
		}

		case GET_DEFAULT_SENSOR:
			return status(AStatus_fromServiceSpecificError(RESULT_NOT_EXIST));

		case CREATE_EVENT_QUEUE:
		case CREATE_ASHMEM_DIRECT_CHANNEL:
		case CREATE_GRALLOC_DIRECT_CHANNEL:
			return status(AStatus_fromExceptionCode(EX_UNSUPPORTED_OPERATION));
		}
		return STATUS_UNKNOWN_TRANSACTION;
	}

	/* Android_binder_session::Session */

	Dataspace_capability dataspace() override { return _ds.cap(); }

	void callback_sigh(Signal_context_capability) override { }

	void fd_dataspace(unsigned, Dataspace_capability) override { }

	Transact_result transact(uint32_t, uint32_t code, uint32_t flags, uint32_t len) override
	{
		if (code <= GET_SENSOR_LIST && _calls[code]++ == 0)
			log(label(), ": ", name(code), " (logged once)");
		else if (code > GET_SENSOR_LIST)
			warning(label(), ": unknown transaction ", code);

		if (len > TXN_SIZE) return { STATUS_BAD_VALUE, 0 };

		AParcel *out = Android_binder::parcel_create();
		if (!out) return { STATUS_NO_MEMORY, 0 };

		binder_status_t const status = _reply(code, out);

		uint32_t reply_len = 0;
		if (!(flags & FLAG_ONEWAY) && status == STATUS_OK) {
			size_t const size = Android_binder::parcel_size(out);
			if (size <= TXN_SIZE) {
				Genode::memcpy(_ds.local_addr<uint8_t>(), Android_binder::parcel_data(out), size);
				reply_len = uint32_t(size);
			}
		}
		AParcel_delete(out);
		return { status, reply_len };
	}
};


struct Sensor_manager::Root : Root_component<Session_component>
{
	Env &_env;

	Create_result _create_session(char const *args) override
	{
		Session_label const label    = label_from_args(args);
		Session_label const instance = label.last_element();

		if (instance != "android.frameworks.sensorservice.ISensorManager/default") {
			warning("denied instance '", instance, "' of ", label);
			return Session_error::DENIED;
		}
		return *new (md_alloc())
			Session_component(_env, session_resources_from_args(args), label);
	}

	Root(Env &env, Allocator &md_alloc)
	: Root_component<Session_component>(env.ep(), md_alloc), _env(env) { }
};


/*
 * Client of the sensor HAL: ISensors of android.hardware.sensors (AIDL)
 */
struct Sensor_manager::Sensor_hal
{
	/* the methods of ISensors in declaration order */
	enum Code : uint32_t {
		ACTIVATE = 1, BATCH, CONFIG_DIRECT_REPORT, FLUSH, GET_SENSORS_LIST,
		INITIALIZE };

	enum { SENSOR_TYPE_ACCELEROMETER = 1, FLAG_WAKE_UP = 1 };

	using Client_conn = Android_binder::Client_conn;

	/*
	 * Fast message queue of libfmq, synchronized read/write: the read and
	 * the write counter (bytes, 64 bit), the ring, the event-flag word
	 */
	struct Fmq
	{
		enum { READ_PTR = 0, WRITE_PTR = 8, DATA = 16 };

		size_t const quantum, count;

		static size_t _flag_offset(size_t quantum, size_t count) {
			return (DATA + quantum*count + 7) & ~size_t(7); }

		Attached_ram_dataspace ds;

		Fmq(Env &env, size_t quantum, size_t count)
		:
			quantum(quantum), count(count),
			ds(env.ram(), env.rm(), _flag_offset(quantum, count) + 4)
		{ }

		uint8_t *_at(size_t offset) { return ds.local_addr<uint8_t>() + offset; }

		uint64_t read_ptr()  { return __atomic_load_n((uint64_t *)_at(READ_PTR),  __ATOMIC_ACQUIRE); }
		uint64_t write_ptr() { return __atomic_load_n((uint64_t *)_at(WRITE_PTR), __ATOMIC_ACQUIRE); }

		void read_ptr(uint64_t v) { __atomic_store_n((uint64_t *)_at(READ_PTR), v, __ATOMIC_RELEASE); }

		uint8_t const *element(uint64_t ptr) { return _at(DATA + size_t(ptr % (quantum*count))); }

		/* parcelable: the non-null marker, then the size and the fields */
		static int32_t _begin(AParcel *p)
		{
			AParcel_writeInt32(p, 1);
			int32_t const start = AParcel_getDataPosition(p);
			AParcel_writeInt32(p, 0);
			return start;
		}

		static void _end(AParcel *p, int32_t start)
		{
			int32_t const end = AParcel_getDataPosition(p);
			AParcel_setDataPosition(p, start);
			AParcel_writeInt32(p, end - start);
			AParcel_setDataPosition(p, end);
		}

		/* MQDescriptor of the queue, its memory as file descriptor 'slot' */
		void write_descriptor(AParcel *p, int32_t slot) const
		{
			int32_t const desc = _begin(p);

			struct { int32_t offset; int64_t extent; } const grantors[] = {
				{ READ_PTR,  8 }, { WRITE_PTR, 8 }, { DATA, int64_t(quantum*count) },
				{ int32_t(_flag_offset(quantum, count)), 4 } };

			AParcel_writeInt32(p, 4);
			for (auto const &g : grantors) {
				int32_t const gd = _begin(p);
				AParcel_writeInt32(p, 0);            /* fdIndex */
				AParcel_writeInt32(p, g.offset);
				AParcel_writeInt64(p, g.extent);
				_end(p, gd);
			}

			int32_t const handle = _begin(p);        /* NativeHandle */
			AParcel_writeInt32(p, 1);                /* fds */
			AParcel_writeInt32(p, slot);
			AParcel_writeInt32(p, 0);                /* ints */
			_end(p, handle);

			AParcel_writeInt32(p, int32_t(quantum));
			AParcel_writeInt32(p, 1);                /* kSynchronizedReadWrite */
			_end(p, desc);
		}
	};

	/* Event of android.hardware.sensors: the payload's value at 24 */
	enum { EVENT_SIZE = 96, EVENT_HANDLE = 8, EVENT_TYPE = 12, EVENT_VALUE = 24 };

	/* ISensorsCallback: dynamic sensors, none here */
	struct Callback : Android_binder::Callback
	{
		void on_transact(uint32_t code, AParcel const &) override {
			log("sensor HAL: callback ", code); }
	};

	Env &_env;

	Timer::Connection _timer { _env };

	Signal_handler<Sensor_hal> _timer_handler    { _env.ep(), *this, &Sensor_hal::_handle_timer };
	Signal_handler<Sensor_hal> _callback_handler { _env.ep(), *this, &Sensor_hal::_handle_callback };

	Client_conn _hal { _env, "android.hardware.sensors.ISensors/default" };

	Fmq _events     { _env, EVENT_SIZE, 128 };
	Fmq _wake_locks { _env, 4, 128 };

	Callback _callback { };

	Expanding_reporter _motion { _env, "motion", "motion" };

	using Value = String<16>;

	Value _reported[3] { };   /* the values of the last report */

	static Value _fmt(float v)
	{
		char buf[16];
		snprintf(buf, sizeof(buf), "%.2f", double(v));
		return Value(Cstring(buf));
	}

	int32_t _accel = -1;            /* handle of the accelerometer */
	bool    _polling = false;

	unsigned long _accel_events = 0;
	unsigned      _polls = 0;

	void _handle_timer() { if (_polling) _poll(); else _connect(); }

	void _handle_callback() { _hal.drain(); }

	/* the HAL's program exports the instance after it is up: retry */
	void _connect()
	{
		switch (_hal.open()) {
		case Client_conn::Open_result::OK:     break;
		case Client_conn::Open_result::DENIED: _timer.trigger_once(500*1000); return;
		case Client_conn::Open_result::FAILED: error("sensor HAL: session failed"); return;
		}
		_log_sensors();
		if (!_initialize()) return;
		if (_accel < 0) { warning("sensor HAL: no accelerometer"); return; }

		/* 50 Hz, no batching */
		if (!_call(BATCH, [&] (AParcel *in) {
			AParcel_writeInt32(in, _accel);
			AParcel_writeInt64(in, 20*1000*1000);
			AParcel_writeInt64(in, 0); }, "batch"))
			return;
		if (!_call(ACTIVATE, [&] (AParcel *in) {
			AParcel_writeInt32(in, _accel);
			AParcel_writeBool(in, true); }, "activate"))
			return;

		log("sensor HAL: accelerometer ", Hex(_accel), " active");
		_polling = true;
		_timer.trigger_periodic(100*1000);
	}

	/* two-way call without results, false on failure */
	bool _call(Code code, auto const &write_args, char const *what)
	{
		AParcel *in    = Android_binder::parcel_create();
		AParcel *reply = Android_binder::parcel_create();
		binder_status_t status = STATUS_OK;
		AStatus *result = nullptr;
		bool ok = false;

		if (in && reply) {
			Android_binder::set_binder_codec(in, &_hal.codec());
			write_args(in);
			ok = _hal.transact(code, *in, false, reply, &status) == Client_conn::Transact_result::OK
			  && status == STATUS_OK
			  && AParcel_readStatusHeader(reply, &result) == STATUS_OK
			  && AStatus_isOk(result);
		}
		if (!ok)
			error("sensor HAL: ", what, " failed, status ", status,
			      result ? " exception " : "", result ? AStatus_getExceptionCode(result) : 0);

		if (result) AStatus_delete(result);
		if (reply)  AParcel_delete(reply);
		if (in)     AParcel_delete(in);
		return ok;
	}

	bool _initialize()
	{
		enum { EVENTS_FD = 0, WAKE_LOCKS_FD = 1 };

		if (_hal.register_callback(_callback) < 0
		 || !_hal.fd_dataspace(EVENTS_FD,     _events.ds.cap())
		 || !_hal.fd_dataspace(WAKE_LOCKS_FD, _wake_locks.ds.cap())) {
			error("sensor HAL: cannot pass the queues");
			return false;
		}
		_hal.callback_sigh(_callback_handler);

		if (!_call(INITIALIZE, [&] (AParcel *in) {
			_events.write_descriptor(in, EVENTS_FD);
			_wake_locks.write_descriptor(in, WAKE_LOCKS_FD);
			AParcel_writeStrongBinder(in, Client_conn::binder(_callback)); }, "initialize"))
			return false;

		log("sensor HAL: initialized, event queue of ", _events.count, " events");
		return true;
	}

	void _poll()
	{
		uint64_t       r = _events.read_ptr();
		uint64_t const w = _events.write_ptr();

		float v[3] { };
		bool  got = false;

		for (; r < w; r += EVENT_SIZE) {
			uint8_t const *e = _events.element(r);
			int32_t handle = 0, type = 0;
			Genode::memcpy(&handle, e + EVENT_HANDLE, 4);
			Genode::memcpy(&type,   e + EVENT_TYPE,   4);

			/* meta-data events carry the sensor's handle as well */
			if (handle != _accel || type != SENSOR_TYPE_ACCELEROMETER) continue;

			Genode::memcpy(v, e + EVENT_VALUE, sizeof(v));
			_accel_events++;
			got = true;
		}
		_events.read_ptr(r);

		if (!got) return;

		/* a report on a change, in steps of 0.01 m/s^2 */
		Value const now[3] { _fmt(v[0]), _fmt(v[1]), _fmt(v[2]) };
		if (now[0] != _reported[0] || now[1] != _reported[1] || now[2] != _reported[2]) {
			_motion.generate([&] (Generator &g) {
				g.node("accelerometer", [&] {
					g.attribute("x", now[0]);
					g.attribute("y", now[1]);
					g.attribute("z", now[2]); }); });
			for (unsigned i = 0; i < 3; i++) _reported[i] = now[i];
		}

		/* the latest event every 10 s */
		if (_polls++ % 100 == 0)
			log("accelerometer: x ", v[0], " y ", v[1], " z ", v[2], " m/s^2 (",
			    _accel_events, " events)");
	}

	using Text = String<128>;

	static Text _read_string(AParcel const *p)
	{
		char buf[128] { };
		struct Buf { char *ptr; size_t len; } b { buf, sizeof(buf) };

		auto alloc = [] (void *data, int32_t len, char **out) {
			Buf &b = *(Buf *)data;
			if (len < 0 || size_t(len) > b.len) return false;
			*out = b.ptr;
			return true;
		};
		return AParcel_readString(p, &b, alloc) == STATUS_OK ? Text(Cstring(buf)) : Text("?");
	}

	/* one SensorInfo: its size, then the fields in declaration order */
	void _log_sensor_info(AParcel const *p)
	{
		int32_t const start = AParcel_getDataPosition(p);

		int32_t size = 0, handle = 0, version = 0, type = 0, min_delay = 0,
		        fifo_reserved = 0, fifo_max = 0, max_delay = 0, flags = 0;
		float   max_range = 0, resolution = 0, power = 0;

		AParcel_readInt32(p, &size);
		AParcel_readInt32(p, &handle);
		Text const name   = _read_string(p);
		Text const vendor = _read_string(p);
		AParcel_readInt32(p, &version);
		AParcel_readInt32(p, &type);
		Text const type_name = _read_string(p);
		AParcel_readFloat(p, &max_range);
		AParcel_readFloat(p, &resolution);
		AParcel_readFloat(p, &power);
		AParcel_readInt32(p, &min_delay);
		AParcel_readInt32(p, &fifo_reserved);
		AParcel_readInt32(p, &fifo_max);
		(void)_read_string(p);                       /* requiredPermission */
		AParcel_readInt32(p, &max_delay);
		AParcel_readInt32(p, &flags);

		if (type == SENSOR_TYPE_ACCELEROMETER && !(flags & FLAG_WAKE_UP) && _accel < 0)
			_accel = handle;

		log("sensor ", Hex(handle), " '", name, "' (", vendor, ") type ", type,
		    " ", type_name, " range ", max_range, " resolution ", resolution,
		    " delay ", min_delay, "-", max_delay, " us flags ", Hex(flags));

		AParcel_setDataPosition(p, start + size);   /* fields of later versions */
	}

	void _log_sensors()
	{
		AParcel *in    = Android_binder::parcel_create();
		AParcel *reply = Android_binder::parcel_create();
		binder_status_t status = STATUS_OK;
		AStatus *result = nullptr;
		int32_t  count  = 0;

		if (!in || !reply
		 || _hal.transact(GET_SENSORS_LIST, *in, false, reply, &status) != Client_conn::Transact_result::OK
		 || status != STATUS_OK
		 || AParcel_readStatusHeader(reply, &result) != STATUS_OK
		 || !AStatus_isOk(result)
		 || AParcel_readInt32(reply, &count) != STATUS_OK) {
			error("sensor HAL: getSensorsList failed, status ", status);
		} else {
			log("sensor HAL: ", count, " sensors");
			for (int32_t i = 0; i < count; i++) {
				int32_t non_null = 0;
				AParcel_readInt32(reply, &non_null);
				if (non_null) _log_sensor_info(reply);
			}
		}
		if (result) AStatus_delete(result);
		if (reply)  AParcel_delete(reply);
		if (in)     AParcel_delete(in);
	}

	Sensor_hal(Env &env) : _env(env)
	{
		_timer.sigh(_timer_handler);
		_connect();
	}
};


struct Sensor_manager::Main
{
	Env &_env;

	Sliced_heap _sliced_heap { _env.ram(), _env.rm() };

	Root _root { _env, _sliced_heap };

	Attached_rom_dataspace _config { _env, "config" };

	Constructible<Sensor_hal> _hal { };

	Main(Env &env) : _env(env)
	{
		_env.parent().announce(_env.ep().manage(_root));

		if (_config.node().has_sub_node("sensor_hal"))
			_hal.construct(_env);
	}
};


void Libc::Component::construct(Libc::Env &env)
{
	static Sensor_manager::Main main(env);
}
