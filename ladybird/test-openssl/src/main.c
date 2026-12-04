/*
 * Run-time test of OpenSSL 3 (libcrypto3, libssl3), curl 8 (libcurl8), and
 * libpsl on Genode: known-answer tests, key generation, signatures, a
 * file:// transfer, and public-suffix lookups
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#include <curl/curl.h>
#include <libpsl.h>

static int failed;

static void check(int ok, char const *what)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok) {
		failed++;
		ERR_print_errors_fp(stdout);
	}
}

static char *hex(unsigned char const *buf, size_t len)
{
	static char out[2*256 + 1];
	size_t i;
	for (i = 0; i < len && i < 256; i++)
		sprintf(out + 2*i, "%02x", buf[i]);
	out[2*i] = 0;
	return out;
}

static size_t unhex(char const *s, unsigned char *out)
{
	size_t n = strlen(s)/2, i;
	for (i = 0; i < n; i++) {
		unsigned v;
		sscanf(s + 2*i, "%2x", &v);
		out[i] = (unsigned char)v;
	}
	return n;
}


/*******************
 ** OpenSSL tests **
 *******************/

static void test_sha256(void)
{
	unsigned char md[32];
	unsigned int len = 0;
	EVP_Digest("abc", 3, md, &len, EVP_sha256(), NULL);
	printf("SHA-256(\"abc\") = %s\n", hex(md, len));
	check(len == 32 && !strcmp(hex(md, len),
	      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
	      "SHA-256 known answer");
}

static void test_hmac(void)
{
	/* RFC 4231, test case 2 */
	char const *data = "what do ya want for nothing?";
	unsigned char mac[32];
	size_t len = 0;
	EVP_Q_mac(NULL, "HMAC", NULL, "SHA256", NULL, "Jefe", 4,
	          (unsigned char const *)data, strlen(data), mac, sizeof(mac), &len);
	printf("HMAC-SHA256 = %s\n", hex(mac, len));
	check(len == 32 && !strcmp(hex(mac, len),
	      "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
	      "HMAC-SHA256 known answer (RFC 4231)");
}

static void test_aes_gcm(void)
{
	/* the GCM specification (McGrew/Viega), test case 4 */
	unsigned char key[16], iv[12], pt[60], aad[20], ct[64], tag[16], out[64];
	size_t key_len = unhex("feffe9928665731c6d6a8f9467308308", key);
	size_t iv_len  = unhex("cafebabefacedbaddecaf888", iv);
	size_t pt_len  = unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da"
	                       "2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525"
	                       "b16aedf5aa0de657ba637b39", pt);
	size_t aad_len = unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad);
	int len = 0, ct_len = 0, out_len = 0, ok;

	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
	EVP_EncryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, NULL, NULL);
	EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL);
	EVP_EncryptInit_ex(ctx, NULL, NULL, key, iv);
	EVP_EncryptUpdate(ctx, NULL, &len, aad, (int)aad_len);
	EVP_EncryptUpdate(ctx, ct, &len, pt, (int)pt_len);
	ct_len = len;
	EVP_EncryptFinal_ex(ctx, ct + ct_len, &len);
	ct_len += len;
	EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, 16, tag);
	EVP_CIPHER_CTX_free(ctx);
	(void)key_len;

	printf("AES-128-GCM tag = %s\n", hex(tag, 16));
	check(ct_len == 60 && !strcmp(hex(ct, 60),
	      "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
	      "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091")
	      && !strcmp(hex(tag, 16), "5bc94fbc3221a5db94fae95ae7121a47"),
	      "AES-128-GCM encryption known answer");

	ctx = EVP_CIPHER_CTX_new();
	EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, NULL, NULL);
	EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, (int)iv_len, NULL);
	EVP_DecryptInit_ex(ctx, NULL, NULL, key, iv);
	EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len);
	EVP_DecryptUpdate(ctx, out, &len, ct, ct_len);
	out_len = len;
	EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag);
	ok = EVP_DecryptFinal_ex(ctx, out + out_len, &len) == 1;
	out_len += len;
	EVP_CIPHER_CTX_free(ctx);
	check(ok && out_len == (int)pt_len && !memcmp(out, pt, pt_len),
	      "AES-128-GCM decryption and tag verification");

	/* a modified tag must be refused */
	tag[0] ^= 1;
	ctx = EVP_CIPHER_CTX_new();
	EVP_DecryptInit_ex(ctx, EVP_aes_128_gcm(), NULL, key, iv);
	EVP_DecryptUpdate(ctx, NULL, &len, aad, (int)aad_len);
	EVP_DecryptUpdate(ctx, out, &len, ct, ct_len);
	EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, 16, tag);
	ok = EVP_DecryptFinal_ex(ctx, out + len, &len) != 1;
	EVP_CIPHER_CTX_free(ctx);
	check(ok, "AES-128-GCM refuses a modified tag");
}

static void test_x25519(void)
{
	/* RFC 7748, section 6.1 */
	unsigned char a_priv[32], b_pub[32], secret[32];
	size_t len = sizeof(secret);
	unhex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a", a_priv);
	unhex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f", b_pub);

	EVP_PKEY *a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, a_priv, 32);
	EVP_PKEY *b = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, b_pub, 32);
	EVP_PKEY_CTX *ctx = EVP_PKEY_CTX_new(a, NULL);
	int ok = ctx && EVP_PKEY_derive_init(ctx) == 1
	      && EVP_PKEY_derive_set_peer(ctx, b) == 1
	      && EVP_PKEY_derive(ctx, secret, &len) == 1;
	printf("X25519 shared secret = %s\n", hex(secret, len));
	check(ok && len == 32 && !strcmp(hex(secret, len),
	      "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742"),
	      "X25519 known answer (RFC 7748)");
	EVP_PKEY_CTX_free(ctx);
	EVP_PKEY_free(a);
	EVP_PKEY_free(b);
}

static void sign_verify(EVP_PKEY *key, char const *what)
{
	char const *msg = "message to be signed";
	unsigned char sig[1024];
	size_t sig_len = sizeof(sig);
	int ok, ok_bad;

	EVP_MD_CTX *md = EVP_MD_CTX_new();
	ok = EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, key) == 1
	  && EVP_DigestSign(md, sig, &sig_len, (unsigned char const *)msg, strlen(msg)) == 1;
	EVP_MD_CTX_free(md);

	md = EVP_MD_CTX_new();
	ok = ok && EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, key) == 1
	        && EVP_DigestVerify(md, sig, sig_len, (unsigned char const *)msg, strlen(msg)) == 1;
	EVP_MD_CTX_free(md);

	md = EVP_MD_CTX_new();
	EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, key);
	ok_bad = EVP_DigestVerify(md, sig, sig_len, (unsigned char const *)"other message", 13) != 1;
	EVP_MD_CTX_free(md);
	ERR_clear_error();

	printf("%s signature (%zu bytes): %.32s...\n", what, sig_len, hex(sig, sig_len));
	check(ok, what);
	check(ok_bad, "signature does not verify another message");
}

static void test_ecdsa(void)
{
	EVP_PKEY *key = EVP_EC_gen("P-256");
	check(key != NULL, "EC P-256 key generation");
	if (key) sign_verify(key, "ECDSA P-256 SHA-256 sign and verify");
	EVP_PKEY_free(key);
}

static void test_rsa(void)
{
	EVP_PKEY *key = EVP_RSA_gen(2048);
	check(key != NULL && EVP_PKEY_get_bits(key) == 2048, "RSA-2048 key generation");
	if (key) sign_verify(key, "RSA-2048 PKCS#1 v1.5 SHA-256 sign and verify");
	EVP_PKEY_free(key);
}

static void test_ml_kem(void)
{
	EVP_PKEY *key = EVP_PKEY_Q_keygen(NULL, NULL, "ML-KEM-768");
	unsigned char ct[2048], s1[32], s2[32];
	size_t ct_len = sizeof(ct), s1_len = sizeof(s1), s2_len = sizeof(s2);
	EVP_PKEY_CTX *ctx;
	int ok = key != NULL;

	ctx = EVP_PKEY_CTX_new(key, NULL);
	ok = ok && EVP_PKEY_encapsulate_init(ctx, NULL) == 1
	        && EVP_PKEY_encapsulate(ctx, ct, &ct_len, s1, &s1_len) == 1;
	EVP_PKEY_CTX_free(ctx);
	ctx = EVP_PKEY_CTX_new(key, NULL);
	ok = ok && EVP_PKEY_decapsulate_init(ctx, NULL) == 1
	        && EVP_PKEY_decapsulate(ctx, s2, &s2_len, ct, ct_len) == 1;
	EVP_PKEY_CTX_free(ctx);
	EVP_PKEY_free(key);
	check(ok && s1_len == 32 && s2_len == 32 && !memcmp(s1, s2, 32),
	      "ML-KEM-768 key generation, encapsulation, decapsulation");
}

static void test_rand(void)
{
	unsigned char a[32], b[32];
	int ok = RAND_bytes(a, sizeof(a)) == 1 && RAND_bytes(b, sizeof(b)) == 1;
	printf("RAND_bytes = %s\n", hex(a, sizeof(a)));
	check(ok && memcmp(a, b, sizeof(a)), "RAND_bytes");
}

static void test_ssl(void)
{
	char const *ca_file = "/etc/ssl/certs/ca-certificates.crt";
	SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
	SSL *ssl = ctx ? SSL_new(ctx) : NULL;
	int certs = -1;

	printf("TLS cipher list: %.60s...\n", ssl ? SSL_get_cipher_list(ssl, 0) : "-");
	check(ctx && ssl, "libssl TLS client context");

	/* the CA bundle of the VFS, as curl loads it for CURLOPT_CAINFO */
	if (ctx && SSL_CTX_load_verify_file(ctx, ca_file) == 1) {
		STACK_OF(X509_OBJECT) *objs = X509_STORE_get0_objects(SSL_CTX_get_cert_store(ctx));
		certs = sk_X509_OBJECT_num(objs);
	}
	printf("%s: %d certificates\n", ca_file, certs);
	check(certs > 0, "CA bundle loaded");

	SSL_free(ssl);
	SSL_CTX_free(ctx);
}


/****************
 ** curl tests **
 ****************/

struct buffer { char data[256]; size_t len; };

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	struct buffer *b = userdata;
	size_t n = size*nmemb;
	if (b->len + n >= sizeof(b->data)) return 0;
	memcpy(b->data + b->len, ptr, n);
	b->len += n;
	b->data[b->len] = 0;
	return n;
}

static void test_curl(void)
{
	curl_version_info_data const *info = curl_version_info(CURLVERSION_NOW);
	char const * const *p;
	struct buffer buf = { { 0 }, 0 };
	CURLcode res;
	CURL *curl;

	check(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK, "curl_global_init");
	printf("curl %s, host %s, %s, zlib %s\n", info->version, info->host,
	       info->ssl_version, info->libz_version);
	printf("curl protocols:");
	for (p = info->protocols; *p; p++) printf(" %s", *p);
	printf("\ncurl features:");
	for (p = info->feature_names; *p; p++) printf(" %s", *p);
	printf("\n");
	check(info->ssl_version && !strncmp(info->ssl_version, "OpenSSL/3.6.5", 13)
	      && (info->features & CURL_VERSION_LIBZ) && (info->features & CURL_VERSION_PSL)
	      && (info->features & CURL_VERSION_IPV6), "curl_version_info");

	curl = curl_easy_init();
	{
		char *ca = NULL;
		curl_easy_getinfo(curl, CURLINFO_CAINFO, &ca);
		printf("curl default CA bundle: %s\n", ca ? ca : "(none)");
	}
	curl_easy_setopt(curl, CURLOPT_URL, "file:///data/hello.txt");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
	res = curl_easy_perform(curl);
	printf("file:///data/hello.txt: %s, \"%s\"\n", curl_easy_strerror(res), buf.data);
	check(res == CURLE_OK && !strcmp(buf.data, "Hello from the VFS of Genode"),
	      "curl file:// transfer");
	curl_easy_cleanup(curl);
	curl_global_cleanup();
}


/******************
 ** libpsl tests **
 ******************/

static void test_psl(void)
{
	psl_ctx_t const *psl = psl_builtin();
	static char const *const suffixes[][2] = {
		{ "com", "1" }, { "co.uk", "1" }, { "github.io", "1" },
		{ "example.com", "0" }, { "www.example.co.uk", "0" }
	};
	static char const *const domains[][2] = {
		{ "www.example.com", "example.com" },
		{ "a.b.example.co.uk", "example.co.uk" },
		{ "foo.bar.github.io", "bar.github.io" },
		{ "com", NULL }
	};
	unsigned i;

	printf("libpsl %s, %d built-in suffixes, list sha1 %s\n", psl_get_version(),
	       psl_suffix_count(psl), psl_builtin_sha1sum());
	check(psl != NULL, "psl_builtin");

	for (i = 0; i < sizeof(suffixes)/sizeof(suffixes[0]); i++) {
		int r = psl_is_public_suffix(psl, suffixes[i][0]);
		char what[96];
		printf("psl_is_public_suffix(%s) = %d\n", suffixes[i][0], r);
		snprintf(what, sizeof(what), "public suffix %s", suffixes[i][0]);
		check(r == atoi(suffixes[i][1]), what);
	}
	for (i = 0; i < sizeof(domains)/sizeof(domains[0]); i++) {
		char const *r = psl_registrable_domain(psl, domains[i][0]);
		char what[96];
		printf("psl_registrable_domain(%s) = %s\n", domains[i][0], r ? r : "(null)");
		snprintf(what, sizeof(what), "registrable domain of %s", domains[i][0]);
		check(domains[i][1] ? (r && !strcmp(r, domains[i][1])) : !r, what);
	}
}


int main(void)
{
	/*
	 * The CPU capabilities are known once libcrypto is initialized, the
	 * information strings are fixed at their first query
	 */
	OPENSSL_init_crypto(OPENSSL_INIT_LOAD_CRYPTO_STRINGS, NULL);
	printf("%s\n", OpenSSL_version(OPENSSL_VERSION));
	printf("%s\n", OpenSSL_version(OPENSSL_DIR));
	printf("%s\n", OpenSSL_version(OPENSSL_CPU_INFO));

	test_sha256();
	test_hmac();
	test_aes_gcm();
	test_x25519();
	test_ecdsa();
	test_rsa();
	test_ml_kem();
	test_rand();
	test_ssl();
	test_curl();
	test_psl();

	printf("%s: %d failed\n", failed ? "test failed" : "test succeeded", failed);
	return failed ? 1 : 0;
}
