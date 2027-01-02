/*
 * \brief  Host test of outgoing SMS:
 *         c++ -std=c++20 -I../src/include -idirafter <genode>/repos/base/include \
 *             test_sms_pdu.cc ../src/lib/sms_pdu/sms_pdu.cc \
 *             ../src/lib/rild_modem/logic.cc && ./a.out
 */

/*
 * SPDX-License-Identifier: MIT
 */

#include <rild_modem/logic.h>
#include <sms_pdu/sms_pdu.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

using namespace Modem::Sms;

static unsigned failed;

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failed++; } } while (0)

struct Submit
{
	uint8_t  tpdu[MAX_TPDU];
	unsigned parts;
	unsigned len;

	Submit(std::string const &text, unsigned part = 1)
	:
		parts(submit_parts(text.c_str())),
		len(encode_submit("+41791234567", text.c_str(), 7, false,
		                  tpdu, sizeof(tpdu), part, 0x42))
	{ }

	/* first octet, reference, address (2 + 6), PID, DCS, VP, UDL */
	uint8_t dcs() const { return tpdu[11]; }
	uint8_t udl() const { return tpdu[13]; }
	uint8_t const *ud() const { return tpdu + 14; }

	std::string hex() const
	{
		std::string s;
		char b[3];
		for (unsigned i = 0; i < len; i++) { snprintf(b, sizeof(b), "%02X", tpdu[i]); s += b; }
		return s;
	}

	/* what the network makes of it for the receiver */
	std::vector<uint8_t> deliver() const
	{
		std::vector<uint8_t> d { uint8_t(0x04 | (tpdu[0] & 0x40)) };
		d.insert(d.end(), tpdu + 2, tpdu + 12);                   /* address, PID, DCS */
		for (uint8_t c : { 0x72, 0x10, 0x20, 0x51, 0x11, 0x00, 0x40 }) d.push_back(c);
		d.insert(d.end(), tpdu + 13, tpdu + len);                 /* UDL, UD */
		return d;
	}

	Deliver received() const
	{
		auto const d = deliver();
		return decode_deliver(d.data(), unsigned(d.size()), false);
	}

	std::string text() const { Deliver const d = received(); return d.valid ? d.text : "invalid"; }
};

static std::string repeat(char const *s, unsigned n)
{
	std::string r;
	while (n--) r += s;
	return r;
}

/*
 * The modem logic sends the parts one after the other
 */

static unsigned long now;

struct Fake_radio : Rild_modem::Radio
{
	std::vector<std::string> pdus { };

	void send_sms(char const *, char const *pdu, unsigned) override { pdus.push_back(pdu); }

	void enable_modem(bool) override { }
	void set_radio_power(bool) override { }
	void get_icc_card_status() override { }
	void supply_pin(char const *, char const *) override { }
	void set_preferred_data_modem() override { }
	void set_allowed_network_types(int32_t) override { }
	void set_initial_attach_apn(char const *) override { }
	void query_registration() override { }
	void get_baseband_version() override { }
	void ack_sms(bool) override { }
	void dial(char const *) override { }
	void get_current_calls() override { }
	void accept_call() override { }
	void hangup(int32_t) override { }
	void reject_call() override { }
	void get_last_call_fail_cause() override { }
	void set_mute(bool) override { }
	void setup_data_call(char const *, int, bool) override { }
	void deactivate_data_call(int32_t) override { }
	void get_data_call_list() override { }
	void gave_up(char const *) override { }
};

static void test_logic()
{
	using namespace Rild_modem;
	using Result = State::Sent::State;

	std::string const text = repeat("\u0436", 150);   /* 3 parts */

	struct Setup
	{
		Fake_radio radio { };
		Logic logic { radio, [] { return now; } };

		Setup(std::string const &text)
		{
			static Config cfg;
			cfg = Config { };
			cfg.send_count = 1;
			cfg.sends[0].id = 5;
			snprintf(cfg.sends[0].to,   sizeof(cfg.sends[0].to),   "+41791234567");
			snprintf(cfg.sends[0].text, sizeof(cfg.sends[0].text), "%s", text.c_str());
			logic.connected();
			logic.apply(cfg);
		}

		Result result() { return logic.state().sent[0].state; }
	};

	{
		Setup s(text);
		CHECK(s.radio.pdus.size() == 1 && s.result() == Result::PENDING);
		s.logic.on_sms_sent(5, true, 0);
		CHECK(s.radio.pdus.size() == 2 && s.result() == Result::PENDING);

		/* the time-out counts per part */
		now += 9000; s.logic.tick();
		s.logic.on_sms_sent(5, true, 0);
		now += 9000; s.logic.tick();
		CHECK(s.radio.pdus.size() == 3 && s.result() == Result::PENDING);
		s.logic.on_sms_sent(5, true, 0);
		CHECK(s.radio.pdus.size() == 3 && s.result() == Result::SENT);

		for (unsigned i = 0; i < 3 && i < s.radio.pdus.size(); i++)
			CHECK(s.radio.pdus[i].substr(28, 12) == "05000305030" + std::to_string(i + 1));
	}
	{
		/* a part that fails ends the message */
		Setup s(text);
		s.logic.on_sms_sent(5, true, 0);
		s.logic.on_sms_sent(5, false, 2);
		CHECK(s.radio.pdus.size() == 2 && s.result() == Result::FAILED);
	}
	{
		/* a late answer to the first part is no success of the message */
		Setup s(text);
		now += 11000; s.logic.tick();
		CHECK(s.result() == Result::FAILED);
		s.logic.on_sms_sent(5, true, 0);
		CHECK(s.radio.pdus.size() == 1 && s.result() == Result::FAILED);
	}
	{
		/* also if a newer message took its place meanwhile */
		Setup s(text);
		now += 11000; s.logic.tick();
		static Config cfg;
		cfg = Config { };
		cfg.send_count = 2;
		for (unsigned i = 0; i < 2; i++) {
			cfg.sends[i].id = 5 + i;
			snprintf(cfg.sends[i].to,   sizeof(cfg.sends[i].to),   "+41791234567");
			snprintf(cfg.sends[i].text, sizeof(cfg.sends[i].text), "%s", text.c_str());
		}
		s.logic.apply(cfg);
		CHECK(s.radio.pdus.size() == 2);
		s.logic.on_sms_sent(5, true, 0);
		CHECK(s.radio.pdus.size() == 2 && s.result() == Result::FAILED);
	}
	{
		/* one part as before */
		Setup s("hello");
		s.logic.on_sms_sent(5, true, 0);
		CHECK(s.radio.pdus.size() == 1 && s.result() == Result::SENT);
	}
}


int main()
{
	/* ASCII stays 7-bit, the well-known "hellohello" */
	CHECK(Submit("hellohello").hex() == "11070B911497214365F7" "0000AA0A" "E8329BFD4697D9EC37");

	/* Russian as UCS-2, the length in octets */
	CHECK(Submit("\u041f\u0440\u0438\u0432\u0435\u0442").hex()
	      == "11070B911497214365F7" "0008AA0C" "041F04400438043204350442");

	/* mixed text, a character beyond U+FFFF, '`' (not in the 7-bit alphabet) */
	for (char const *t : { "OK, \u0451\u0436! {1}", "\U0001F600 a", "`", "5 \u20ac" }) {
		Submit const s(t);
		CHECK(s.dcs() == 0x08 && s.parts == 1 && s.text() == t);
	}
	CHECK(Submit("a[b]~").dcs() == 0x00);

	/* one SMS: 160 septets, or 70 characters, also of 3 bytes each */
	CHECK(Submit(repeat("a", 160)).parts == 1 && Submit(repeat("a", 161)).parts == 2);
	CHECK(Submit(repeat("[", 80)).parts  == 1 && Submit(repeat("[", 81)).parts  == 2);
	CHECK(Submit(repeat("\u0436", 70)).parts == 1 && Submit(repeat("\u0436", 71)).parts == 2);
	CHECK(Submit(repeat("\u20ac", 70)).text() == repeat("\u20ac", 70));
	CHECK(Submit(repeat("\u0436", 70)).len == 14 + 140);

	/* the header of a part, and the parts of 153 septets or 67 characters */
	CHECK(Submit(repeat("\u0436", 71)).hex().substr(0, 48)
	      == "51070B911497214365F7" "0008AA8C" "050003420201" "04360436");
	CHECK(Submit(repeat("a", 161), 2).hex()
	      == "51070B911497214365F7" "0000AA0F" "050003420202C2E170381C0E8701");
	CHECK(Submit(repeat("a", 306)).parts == 2 && Submit(repeat("a", 307)).parts == 3);
	CHECK(Submit(repeat("\u0436", 134)).parts == 2 && Submit(repeat("\u0436", 135)).parts == 3);
	CHECK(Submit(repeat("a", 161), 3).len == 0 && Submit("a", 2).len == 0 && Submit("a", 0).len == 0);

	/* a receiver joins the parts to the text, no character is torn */
	for (std::string const &t : {
		repeat("0123456789", 100), repeat("[a]", 150), repeat("\u043f\u0440\u0438 ", 140),
		"a" + repeat("\U0001F600", 200), repeat("x", 990) + "\u0451", repeat("\u20ac", 333) }) {

		std::string joined;
		unsigned const parts = Submit(t).parts;
		CHECK(parts > 1 && parts <= 16);
		for (unsigned i = 1; i <= parts; i++) {
			Submit  const part(t, i);
			Deliver const d = part.received();
			CHECK(d.valid && d.concat && d.concat_ref == 0x42 && !d.concat_ref16);
			CHECK(d.concat_total == parts && d.concat_seq == i);
			CHECK(part.dcs() == Submit(t).dcs());
			CHECK(strstr(d.text, "\ufffd") == nullptr);
			joined += d.text;
		}
		CHECK(joined == t);
	}

	/* broken UTF-8: a stray octet, a cut sequence, overlong, a surrogate */
	CHECK(Submit("a\x80" "b").text()     == "a\ufffdb");
	CHECK(Submit("a\xd0").text()         == "a\ufffd");
	CHECK(Submit("\xc0\x80").text()     == "\ufffd\ufffd");
	CHECK(Submit("\xed\xa0\x80").text() == "\ufffd\ufffd\ufffd");

	test_logic();

	if (failed) { printf("%u failed\n", failed); return 1; }
	printf("all passed\n");
	return 0;
}
