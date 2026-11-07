#!/usr/bin/env python3
#
# \brief  Generator of the radio AIDL headers
# \author Ivan Loskutov
# \date   2026-09-27
#
# SPDX-License-Identifier: MIT
#
"""Generate heap-free C++ codecs for a stable AIDL API (the radio HAL, V1).

    tool/aidl_gen.py --aidl aidl/radio --manifest aidl/radio_manifest.txt \\
        --out src/include/radio_aidl

Input: a tree of frozen AIDL files (aidl_api/<package>/<version>/ copied to
<aidl>/<package>/, with the '.hash' file) and a manifest naming the methods
that are used. Output: one header per package (namespace Radio_aidl::<ns>,
'android.hardware.radio.network' -> 'network', 'android.hardware.radio' ->
'radio', any other package -> dots replaced by '_') with

  * enums ('enum class', backing type) and their codecs,
  * parcelables and unions reachable from the manifest's methods (structs
    with 'write'/'read', see src/include/radio_aidl/types.h for the format),
  * per interface: transaction codes of ALL methods (declaration order +
    FIRST_CALL_TRANSACTION), 'method(code)' names, 'encode_<m>' for the
    listed methods,
  * request interfaces: 'template <CONN> bool <m>(CONN &, args)' sending a
    oneway transaction,
  * callback interfaces: 'I<X>_handler' with a virtual (empty) method per
    listed method and 'dispatch_<X>(code, parcel, handler)'; codes of
    unlisted methods go to 'handler.unhandled', unknown codes return false.

Manifest syntax ('#' comments):

    interface <qualified name>      requests (the client calls them)
    callback  <qualified name>      responses/indications (the client serves them)
        <method> [<method> ...]     indented: methods to generate
    capacity <key> <n>              fixed capacity: <owner>.<field> or
                                    <interface>.<method>.<arg> (array count or
                                    string capacity), or an element type
                                    (qualified, or int/byte/String/...) for
                                    every array of it. Default: 16 elements,
                                    256-byte strings.
"""
import argparse, os, re, sys
from dataclasses import dataclass, field


class Aidl_error(Exception):
	pass


FIRST_CALL       = 1           # FIRST_CALL_TRANSACTION
DEFAULT_CAPACITY = 16
DEFAULT_STRING   = 256
RADIO            = "android.hardware.radio"
PRIMITIVES       = {"int", "long", "boolean", "byte", "char", "String", "void", "float", "double"}


@dataclass(frozen=True)
class Type:
	name:     str
	array:    bool = False
	nullable: bool = False


@dataclass
class Field:
	name: str
	type: Type


@dataclass
class Const:
	name:  str
	type:  Type
	value: int


@dataclass
class Arg:
	direction: str
	type:      Type
	name:      str


@dataclass
class Method:
	name:   str
	args:   list
	oneway: bool
	ret:    str


@dataclass
class Decl:
	kind:    str                 # parcelable, union, enum, interface
	package: str
	name:    str
	file:    str = ""
	imports: dict = field(default_factory=dict)
	fields:  list = field(default_factory=list)
	consts:  list = field(default_factory=list)
	values:  list = field(default_factory=list)      # enum: [(name, value)]
	backing: str = "byte"
	methods: list = field(default_factory=list)
	hash:    str = ""

	@property
	def qname(self):
		return self.package + "." + self.name


#
# Parser
#

TOKEN = re.compile(r"""
	(?P<ws>\s+|//[^\n]*|/\*.*?\*/)
	| (?P<str>"[^"]*")
	| (?P<num>0[xX][0-9a-fA-F]+|[0-9]+)[lL]?
	| (?P<id>[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*)
	| (?P<op><<|>>|[{}()\[\];,=@<>|&~+\-*/^])
	""", re.S | re.X)


def tokenize(text, name):
	out, pos, line = [], 0, 1
	while pos < len(text):
		m = TOKEN.match(text, pos)
		if not m:
			raise Aidl_error("%s:%d: unexpected character %r" % (name, line, text[pos]))
		kind = m.lastgroup
		if kind != "ws":
			val = m.group(kind)
			out.append((kind, int(val, 0) if kind == "num" else val, line))
		line += m.group(0).count("\n")
		pos = m.end()
	return out


class Parser:

	def __init__(self, text, name):
		self.name = name
		self.toks = tokenize(text, name)
		self.i = 0

	def error(self, msg):
		line = self.toks[self.i][2] if self.i < len(self.toks) else (self.toks[-1][2] if self.toks else 0)
		raise Aidl_error("%s:%d: %s" % (self.name, line, msg))

	def peek(self, k=0):
		j = self.i + k
		return self.toks[j][1] if j < len(self.toks) else None

	def kind(self):
		return self.toks[self.i][0] if self.i < len(self.toks) else None

	def next(self):
		if self.i >= len(self.toks):
			self.error("unexpected end of file")
		self.i += 1
		return self.toks[self.i - 1][1]

	def accept(self, val):
		if self.peek() == val:
			self.i += 1
			return True
		return False

	def expect(self, val):
		if not self.accept(val):
			self.error("expected %r, got %r" % (val, self.peek()))

	def ident(self):
		if self.kind() != "id":
			self.error("expected identifier, got %r" % (self.peek(),))
		return self.next()

	def annotations(self):
		"""{name: argument text or None}"""
		out = {}
		while self.accept("@"):
			name = self.ident()
			arg = None
			if self.accept("("):
				depth, parts = 1, []
				while depth:
					t = self.next()
					if t == "(":
						depth += 1
					elif t == ")":
						depth -= 1
						if not depth:
							break
					parts.append(str(t))
				arg = " ".join(parts)
			out[name] = arg
		return out

	def type(self, nullable=False):
		name = self.ident()
		if name == "List":
			self.error("List<> is not supported")
		array = False
		if self.accept("["):
			self.expect("]")
			array = True
		return Type(name, array, nullable)

	def expr(self, env):
		"""constant integer expression up to ',' ';' or '}' at depth 0"""
		parts, depth = [], 0
		while True:
			t = self.peek()
			if t is None:
				self.error("unterminated expression")
			if depth == 0 and t in (",", ";", "}"):
				break
			if t == "(":
				depth += 1
			elif t == ")":
				depth -= 1
			kind = self.kind()
			self.next()
			if kind == "id":
				if t not in env:
					self.error("unknown constant %r" % t)
				parts.append("(%d)" % env[t])
			elif kind == "num":
				parts.append(str(t))
			elif kind == "op" and t in "()|&~+-*^<<>>/":
				parts.append("//" if t == "/" else t)
			else:
				self.error("unsupported token %r in expression" % (t,))
		if not parts:
			self.error("empty expression")
		# safe: 'parts' holds only integer literals, operators and parentheses
		try:
			return int(eval(" ".join(parts), {"__builtins__": {}}, {}))
		except Exception as e:
			self.error("bad expression: %s" % e)

	def parse(self):
		self.expect("package")
		package = self.ident()
		self.expect(";")
		imports = {}
		while self.accept("import"):
			q = self.ident()
			self.expect(";")
			imports[q.rsplit(".", 1)[-1]] = q
		annot = self.annotations()
		kind = self.next()
		if kind not in ("parcelable", "union", "enum", "interface"):
			self.error("unsupported declaration %r" % (kind,))
		d = Decl(kind, package, self.ident(), file=self.name, imports=imports)
		self.expect("{")
		if kind == "enum":
			self.enum_body(d, annot)
		elif kind == "interface":
			self.interface_body(d)
		else:
			self.parcelable_body(d)
		self.expect("}")
		if self.i != len(self.toks):
			self.error("trailing tokens after the declaration")
		return d

	def const(self, d):
		t = self.type()
		name = self.ident()
		self.expect("=")
		d.consts.append(Const(name, t, self.expr({c.name: c.value for c in d.consts})))
		self.expect(";")

	def parcelable_body(self, d):
		while self.peek() != "}":
			annot = self.annotations()
			if self.accept("const"):
				self.const(d)
				continue
			t = self.type("nullable" in annot)
			name = self.ident()
			if self.accept("="):
				self.error("field default values are not supported")
			self.expect(";")
			d.fields.append(Field(name, t))

	def enum_body(self, d, annot):
		backing = annot.get("Backing")
		if backing is not None:
			m = re.search(r'type\s*=\s*"(\w+)"', backing)
			if not m or m.group(1) not in ("byte", "int", "long"):
				self.error("bad @Backing %r" % backing)
			d.backing = m.group(1)
		env, nxt = {}, 0
		while self.peek() != "}":
			self.annotations()
			name = self.ident()
			value = self.expr(env) if self.accept("=") else nxt
			d.values.append((name, value))
			env[name] = value
			nxt = value + 1
			if not self.accept(","):
				break

	def interface_body(self, d):
		while self.peek() != "}":
			self.annotations()
			if self.accept("const"):
				self.const(d)
				continue
			oneway = self.accept("oneway")
			ret = self.type()
			name = self.ident()
			self.expect("(")
			args = []
			while self.peek() != ")":
				annot = self.annotations()
				direction = "in"
				if self.peek() in ("in", "out", "inout"):
					direction = self.next()
				if direction != "in":
					self.error("'%s' arguments are not supported" % direction)
				annot.update(self.annotations())
				t = self.type("nullable" in annot)
				args.append(Arg(direction, t, self.ident()))
				if not self.accept(","):
					break
			self.expect(")")
			if self.accept("="):
				self.error("explicit transaction codes are not supported")
			self.expect(";")
			d.methods.append(Method(name, args, oneway, ret.name + ("[]" if ret.array else "")))


def parse(text, name="<aidl>"):
	return Parser(text, name).parse()


#
# Model: all declarations, name resolution
#

class Model:

	def __init__(self, decls, version=1):
		self.types = {}
		self.version = version
		for d in decls:
			if d.qname in self.types:
				raise Aidl_error("%s: %s declared twice" % (d.file, d.qname))
			self.types[d.qname] = d

	def resolve(self, ctx, t):
		"""qualified Type of 't' used in declaration 'ctx'"""
		n = t.name
		if n in PRIMITIVES:
			return t
		for cand in (n, ctx.imports.get(n), ctx.package + "." + n):
			if cand and cand in self.types:
				return Type(cand, t.array, t.nullable)
		raise Aidl_error("%s: unknown type %r in %s" % (ctx.file, n, ctx.qname))

	def decl(self, t):
		return self.types.get(t.name)


def load_tree(root, version=1):
	decls = []
	for pkg in sorted(os.listdir(root)):
		pdir = os.path.join(root, pkg)
		if not os.path.isdir(pdir):
			continue
		hash_ = ""
		hfile = os.path.join(pdir, ".hash")
		if os.path.exists(hfile):
			with open(hfile) as f:
				lines = [l.strip() for l in f if l.strip()]
			hash_ = lines[-1] if lines else ""
		for base, _, files in sorted(os.walk(pdir)):
			for f in sorted(files):
				if f.endswith(".aidl"):
					path = os.path.join(base, f)
					with open(path) as f:
						d = parse(f.read(), path)
					d.hash = hash_
					decls.append(d)
	return Model(decls, version)


def transaction_codes(iface):
	return {m.name: FIRST_CALL + i for i, m in enumerate(iface.methods)}


#
# Manifest
#

@dataclass
class Manifest:
	interfaces: dict = field(default_factory=dict)   # qname -> [methods]
	callbacks:  set  = field(default_factory=set)
	capacity:   dict = field(default_factory=dict)


def parse_manifest(text, name="<manifest>"):
	man, cur = Manifest(), None
	for no, raw in enumerate(text.split("\n"), 1):
		line = raw.split("#", 1)[0]
		words = line.split()
		if not words:
			continue
		if raw[0] in " \t":
			if cur is None:
				raise Aidl_error("%s:%d: method outside an interface" % (name, no))
			man.interfaces[cur].extend(words)
		elif words[0] in ("interface", "callback") and len(words) == 2:
			cur = words[1]
			if cur in man.interfaces:
				raise Aidl_error("%s:%d: %s listed twice" % (name, no, cur))
			man.interfaces[cur] = []
			if words[0] == "callback":
				man.callbacks.add(cur)
		elif words[0] == "capacity" and len(words) == 3 and words[2].isdigit() and int(words[2]) > 0:
			man.capacity[words[1]] = int(words[2])
			cur = None
		else:
			raise Aidl_error("%s:%d: cannot parse %r" % (name, no, raw))
	return man


def manifest_methods(model, man):
	"""[(interface decl, method)] of the manifest, checked"""
	out = []
	for q, names in man.interfaces.items():
		d = model.types.get(q)
		if not d or d.kind != "interface":
			raise Aidl_error("manifest: %s is not an interface" % q)
		byname = {m.name: m for m in d.methods}
		for n in names:
			if n not in byname:
				raise Aidl_error("manifest: %s has no method %s" % (q, n))
			m = byname[n]
			if not m.oneway:
				raise Aidl_error("manifest: %s.%s is not oneway (unsupported)" % (q, n))
			out.append((d, m))
	return out


def closure(model, man):
	"""qualified names of the parcelables, unions and enums reachable from the
	   manifest's methods"""
	reach = set()

	def visit(ctx, t):
		t = model.resolve(ctx, t)
		d = model.decl(t)
		if d is None or d.kind == "interface" or d.qname in reach:
			return
		reach.add(d.qname)
		for f in d.fields:
			visit(d, f.type)

	for iface, m in manifest_methods(model, man):
		for a in m.args:
			visit(iface, a.type)
	return reach


def emit_order(model, reach, package):
	"""declarations of 'package' in 'reach': enums, then the others in
	   dependency order"""
	names = sorted(q for q in reach if model.types[q].package == package)
	enums = [q for q in names if model.types[q].kind == "enum"]
	order, state = list(enums), {}

	def visit(q):
		if state.get(q) == "done":
			return
		if state.get(q) == "busy":
			raise Aidl_error("recursive type %s (unsupported)" % q)
		state[q] = "busy"
		d = model.types[q]
		for f in d.fields:
			dep = model.decl(model.resolve(d, f.type))
			if dep and dep.package == package and dep.kind in ("parcelable", "union"):
				visit(dep.qname)
		state[q] = "done"
		order.append(q)

	for q in names:
		if model.types[q].kind != "enum":
			visit(q)
	return order


#
# C++ emission
#

KEYWORDS = set("""alignas alignof and and_eq asm auto bitand bitor bool break case catch char
	char16_t char32_t class compl const constexpr const_cast continue decltype default delete do
	double dynamic_cast else enum explicit export extern false float for friend goto if inline int
	long mutable namespace new noexcept not not_eq nullptr operator or or_eq private protected
	public register reinterpret_cast return short signed sizeof static static_assert static_cast
	struct switch template this thread_local throw true try typedef typeid typename union unsigned
	using virtual void volatile wchar_t while xor xor_eq""".split())

# members and the locals of the generated 'write'/'read' bodies
MEMBER_RESERVED = {"write", "read", "tag", "Tag", "p", "r", "t", "w"}

# a 'byte' field and a 'byte' constant have the same type (uint8_t, a
# negative constant is emitted modulo 256), so they compare as expected
SCALAR = {"int": "int32_t", "long": "int64_t", "boolean": "bool", "byte": "uint8_t", "char": "char16_t"}
BACKING = {"byte": "int8_t", "int": "int32_t", "long": "int64_t"}
CONST_TYPE = {"int": "int32_t", "long": "int64_t", "byte": "uint8_t", "boolean": "bool"}


def ident(name, reserved=()):
	return name + "_" if name in KEYWORDS or name in reserved else name


def namespace(package):
	if package == RADIO:
		return "radio"
	if package.startswith(RADIO + "."):
		return package[len(RADIO) + 1:].replace(".", "_")
	return package.replace(".", "_")


def short(iface_name):
	"""IRadioNetworkResponse -> RadioNetworkResponse"""
	return iface_name[1:] if iface_name.startswith("I") and iface_name[1:2].isupper() else iface_name


class Emitter:

	def __init__(self, model, man):
		self.model, self.man = model, man
		self.reach = closure(model, man)

	def qual(self, d):
		return "::Radio_aidl::%s::%s" % (namespace(d.package), d.name)

	def capacity(self, key, elem):
		c = self.man.capacity
		if key in c:
			return c[key]
		return c.get(elem, DEFAULT_CAPACITY)

	def cxx(self, ctx, t, key, where):
		"""C++ type of a field/argument; 'where' is 'field', 'request' or 'callback'"""
		t = self.model.resolve(ctx, t)
		d = self.model.decl(t)
		if t.name in ("float", "double", "void"):
			raise Aidl_error("%s: type %s unsupported" % (key, t.name))
		if d is not None and d.kind == "interface":
			if t.array or where != "request":
				raise Aidl_error("%s: interface type %s only supported as request argument" % (key, t.name))
			return "binder"
		if t.array:
			# the elements of such an array are nullable too, 'Vec' has no null element
			if t.nullable and d is not None and d.kind in ("parcelable", "union"):
				raise Aidl_error("%s: @nullable array of %s unsupported" % (key, t.name))
			elem = "::Radio_aidl::Str" if t.name == "String" else (
			       SCALAR[t.name] if t.name in SCALAR else self.qual(d))
			return "::Radio_aidl::Vec<%s, %d>" % (elem, self.capacity(key, t.name))
		if t.name == "String":
			if where == "request":
				return "char const *"
			n = self.man.capacity.get(key)
			return "::Radio_aidl::Str_n<%d>" % n if n else "::Radio_aidl::Str"
		if t.name in SCALAR:
			return SCALAR[t.name]
		if t.nullable and d.kind in ("parcelable", "union"):
			return "::Radio_aidl::Opt<%s>" % self.qual(d)
		return self.qual(d)

	def param(self, ctx, a, key, where):
		"""C++ parameter; 'where' as for 'cxx', or 'wrapper' (request with Callback &)"""
		c = self.cxx(ctx, a.type, key, "request" if where == "wrapper" else where)
		n = ident(a.name)
		if c == "binder":
			return ("::Android_binder::Callback &%s" % n) if where == "wrapper" else ("AIBinder *%s" % n)
		if c == "char const *":
			return "char const *%s" % n
		if self.is_value(ctx, a.type):
			return "%s %s" % (c, n)
		return "%s const &%s" % (c, n)

	def is_value(self, ctx, t):
		t = self.model.resolve(ctx, t)
		if t.array:
			return False
		if t.name in SCALAR:
			return True
		d = self.model.decl(t)
		return d is not None and d.kind == "enum"

	def put_arg(self, ctx, a, key, where):
		c = self.cxx(ctx, a.type, key, where)
		n = ident(a.name)
		if c == "binder":
			return "AParcel_writeStrongBinder(&p, %s) == STATUS_OK" % n
		if c == "char const *":
			return "::Radio_aidl::put_cstring(p, %s)" % n
		return "::Radio_aidl::put(p, %s)" % n

	# declarations

	def enum(self, d):
		b = BACKING[d.backing]
		vals = ",\n".join("\t\t%s = %d" % (ident(n), v) for n, v in d.values)
		out = ["\tenum class %s : %s\n\t{\n%s\n\t};\n" % (d.name, b, vals)]
		seen, cases = set(), []
		for n, v in d.values:
			if v not in seen:
				seen.add(v)
				cases.append("\t\tcase %s::%s: return \"%s\";" % (d.name, ident(n), n))
		out.append("\tinline char const *enum_name(%s v)\n\t{\n\t\tswitch (v) {\n%s\n\t\t}\n"
		           "\t\treturn \"?\";\n\t}\n" % (d.name, "\n".join(cases)))
		return "\n".join(out)

	def enum_codec(self, d):
		q = self.qual(d)
		out = "\ttemplate <> struct Codec<%s> : Enum_codec<%s, %s> { };\n" % (q, q, BACKING[d.backing])
		if d.backing == "byte":
			out += "\ttemplate <unsigned N> struct Codec<Vec<%s, N>> : Byte_vec_codec<%s, N> { };\n" % (q, q)
		return out

	def consts(self, d, indent):
		out = []
		for c in d.consts:
			if c.type.name not in CONST_TYPE or c.type.array:
				raise Aidl_error("%s: const type %s unsupported" % (d.qname, c.type.name))
			value = c.value & 0xff if c.type.name == "byte" else c.value
			out.append("%sstatic constexpr %s %s = %d;" % (indent, CONST_TYPE[c.type.name], ident(c.name), value))
		return "\n".join(out) + ("\n\n" if out else "")

	def parcelable(self, d):
		fields = [(ident(f.name, MEMBER_RESERVED), self.cxx(d, f.type, d.qname + "." + f.name, "field"))
		          for f in d.fields]
		decl = "\n".join("\t\t%s %s { };" % (c, n) for n, c in fields)
		puts = "".join("\n\t\t\t    && ::Radio_aidl::put(p, %s)" % n for n, _ in fields)
		gets = "".join("\t\t\tif (r.more() && !::Radio_aidl::get(p, %s)) return false;\n" % n for n, _ in fields)
		return ("\tstruct %s\n\t{\n%s%s\n\n"
		        "\t\tbool write(AParcel &p) const\n\t\t{\n"
		        "\t\t\t::Radio_aidl::Parcelable_writer w(p);\n"
		        "\t\t\treturn w.ok%s\n\t\t\t    && w.finish();\n\t\t}\n\n"
		        "\t\tbool read(AParcel const &p)\n\t\t{\n"
		        "\t\t\t::Radio_aidl::Parcelable_reader r(p);\n"
		        "\t\t\tif (!r.ok) return false;\n%s"
		        "\t\t\treturn r.finish();\n\t\t}\n\t};\n"
		        % (d.name, self.consts(d, "\t\t"), decl, puts, gets))

	def union(self, d):
		members = [(ident(f.name, MEMBER_RESERVED), self.cxx(d, f.type, d.qname + "." + f.name, "field"))
		           for f in d.fields]
		tags = ", ".join("%s = %d" % (n, i) for i, (n, _) in enumerate(members))
		decl = "\n".join("\t\t%s %s { };" % (c, n) for n, c in members)
		wcases = "\n".join("\t\t\tcase Tag::%s: return ::Radio_aidl::put(p, %s);" % (n, n) for n, _ in members)
		rcases = "\n".join("\t\t\tcase Tag::%s: tag = Tag::%s; return ::Radio_aidl::get(p, %s);" % (n, n, n)
		                   for n, _ in members)
		return ("\tstruct %s\n\t{\n%s"
		        "\t\tenum class Tag : int32_t { %s };\n\n"
		        "\t\tTag tag = Tag::%s;\n\n%s\n\n"
		        "\t\tbool write(AParcel &p) const\n\t\t{\n"
		        "\t\t\tif (!::Radio_aidl::put(p, int32_t(tag))) return false;\n"
		        "\t\t\tswitch (tag) {\n%s\n\t\t\t}\n\t\t\treturn false;\n\t\t}\n\n"
		        "\t\tbool read(AParcel const &p)\n\t\t{\n"
		        "\t\t\tint32_t t = 0;\n"
		        "\t\t\tif (!::Radio_aidl::get(p, t)) return false;\n"
		        "\t\t\tswitch (Tag(t)) {\n%s\n\t\t\t}\n\t\t\treturn false;\n\t\t}\n\t};\n"
		        % (d.name, self.consts(d, "\t\t"), tags, members[0][0], decl, wcases, rcases))

	def interface(self, d):
		listed = self.man.interfaces.get(d.qname, [])
		cb = d.qname in self.man.callbacks
		where = "callback" if cb else "request"
		codes = transaction_codes(d)
		enum = ",\n".join("\t\t\t%s = %d" % (ident(m.name), codes[m.name]) for m in d.methods)
		names = "\n".join("\t\t\t\tcase %d: return \"%s\";" % (codes[m.name], m.name) for m in d.methods)
		byname = {m.name: m for m in d.methods}
		enc = []
		for n in listed:
			m = byname[n]
			key = d.qname + "." + m.name + "."
			params = ", ".join(["AParcel &p"] + [self.param(d, a, key + a.name, where) for a in m.args])
			body = "\n\t\t\t    && ".join(self.put_arg(d, a, key + a.name, where) for a in m.args) or "true"
			enc.append("\t\tstatic bool encode_%s(%s)\n\t\t{\n\t\t\treturn %s;\n\t\t}\n" % (m.name, params, body))
		out = ["\tstruct %s\n\t{\n"
		       "\t\tstatic constexpr char const *descriptor = \"%s\";\n"
		       "\t\tstatic constexpr int32_t     version    = %d;\n"
		       "\t\tstatic constexpr char const *hash       = \"%s\";\n\n%s"
		       "\t\tenum Code : uint32_t {\n%s\n\t\t};\n\n"
		       "\t\t/**\n\t\t * Method name of a transaction code, nullptr if unknown\n\t\t */\n"
		       "\t\tstatic char const *method(uint32_t code)\n\t\t{\n\t\t\tswitch (code) {\n%s\n"
		       "\t\t\t\tdefault: break;\n\t\t\t}\n\t\t\treturn nullptr;\n\t\t}\n%s\t};\n"
		       % (d.name, d.qname, self.model.version, d.hash, self.consts(d, "\t\t"), enum, names,
		          ("\n" + "\n".join(enc)) if enc else "")]
		if cb:
			out.append(self.dispatcher(d, listed, byname))
		else:
			out.extend(self.wrapper(d, byname[n]) for n in listed)
		return "\n\n".join(out)

	def wrapper(self, d, m):
		key = d.qname + "." + m.name + "."
		params = ", ".join(["CONN &conn"] + [self.param(d, a, key + a.name, "wrapper") for a in m.args])
		binders = [a for a in m.args if self.cxx(d, a.type, key + a.name, "request") == "binder"]
		pre = ""
		for a in binders:
			pre += "\t\tAIBinder *const b_%s = ::Radio_aidl::callback_binder(conn, %s);\n" % (a.name, ident(a.name))
		if binders:
			pre += "\t\tif (%s) return false;\n" % " || ".join("!b_" + a.name for a in binders)
		args = ", ".join(["p"] + [("b_" + a.name) if a in binders else ident(a.name) for a in m.args])
		return ("\t/**\n\t * %s.%s (oneway)\n\t */\n"
		        "\ttemplate <typename CONN>\n\tinline bool %s(%s)\n\t{\n%s"
		        "\t\treturn ::Radio_aidl::transact_oneway(conn, %s::%s, [&] (AParcel &p) {\n"
		        "\t\t\treturn %s::encode_%s(%s); });\n\t}\n"
		        % (d.name, m.name, ident(m.name), params, pre, d.name, ident(m.name), d.name, m.name, args))

	def dispatcher(self, d, listed, byname):
		virt, cases = [], []
		for n in listed:
			m = byname[n]
			key = d.qname + "." + m.name + "."
			ps = []
			for a in m.args:
				p = self.param(d, a, key + a.name, "callback")
				ps.append(p[:len(p) - len(ident(a.name))] + "/* %s */" % a.name)
			virt.append("\t\tvirtual void %s(%s) { }" % (ident(m.name), ", ".join(ps)))
			locs = "".join("\t\t\t%s a_%s { };\n" % (self.cxx(d, a.type, key + a.name, "callback"), a.name)
			               for a in m.args)
			cond = " || ".join("!::Radio_aidl::get(in, a_%s)" % a.name for a in m.args)
			call = ", ".join("a_" + a.name for a in m.args)
			check = ("\t\t\tif (%s) {\n\t\t\t\th.decode_error(code, \"%s\");\n\t\t\t\treturn true;\n\t\t\t}\n"
			         % (cond, m.name)) if m.args else ""
			cases.append("\t\tcase %s::%s: {\n%s%s\t\t\th.%s(%s);\n\t\t\treturn true;\n\t\t}\n"
			             % (d.name, ident(m.name), locs, check, ident(m.name), call))
		s = short(d.name)
		return ("\t/**\n\t * Receiver of %s transactions (listed methods decoded)\n\t */\n"
		        "\tstruct %s_handler : ::Genode::Interface\n\t{\n%s%s"
		        "\t\t/* a known method without a decoder in the manifest */\n"
		        "\t\tvirtual void unhandled(uint32_t /* code */, char const * /* method */) { }\n\n"
		        "\t\t/* the parcel of a listed method did not decode */\n"
		        "\t\tvirtual void decode_error(uint32_t /* code */, char const * /* method */) { }\n\t};\n\n"
		        "\t/**\n\t * Decode one incoming %s transaction and call the handler\n"
		        "\t *\n\t * \\return false if 'code' is no method of the interface\n\t */\n"
		        "\tinline bool dispatch_%s(uint32_t code, AParcel const &in, %s_handler &h)\n\t{\n"
		        "%s"
		        "\t\tchar const *name = %s::method(code);\n"
		        "\t\tif (!name) return false;\n"
		        "\t\th.unhandled(code, name);\n\t\treturn true;\n\t}\n"
		        % (d.name, d.name, "\n".join(virt), "\n\n" if virt else "", d.name, s, d.name,
		           ("\t\tswitch (code) {\n%s\t\tdefault: break;\n\t\t}\n" % "".join(cases)) if cases
		           else "\t\t(void)in;   /* no method decoded */\n", d.name))

	# files

	def package_deps(self, package, decls, ifaces):
		deps = set()

		def add(ctx, t):
			d = self.model.decl(self.model.resolve(ctx, t))
			if d is not None and d.kind != "interface" and d.package != package:
				deps.add(d.package)
		for d in decls:
			for f in d.fields:
				add(d, f.type)
		for d in ifaces:
			for n in self.man.interfaces[d.qname]:
				for a in next(m for m in d.methods if m.name == n).args:
					add(d, a.type)
		return deps

	def files(self):
		pkgs = {}
		for q in self.reach:
			pkgs.setdefault(self.model.types[q].package, [[], []])[0].append(q)
		for q in self.man.interfaces:
			pkgs.setdefault(self.model.types[q].package, [[], []])[1].append(self.model.types[q])
		deps = {p: self.package_deps(p, [self.model.types[q] for q in v[0]], v[1]) for p, v in pkgs.items()}

		# include order must be acyclic
		state = {}

		def check(p):
			if state.get(p) == "busy":
				raise Aidl_error("packages depend on each other: %s" % p)
			if state.get(p) != "done":
				state[p] = "busy"
				for q in deps[p]:
					check(q)
				state[p] = "done"
		for p in pkgs:
			check(p)

		return {namespace(p) + ".h": self.header(p, pkgs[p][1], deps[p]) for p in sorted(pkgs)}

	def header(self, package, ifaces, deps):
		ns = namespace(package)
		guard = "_INCLUDE__RADIO_AIDL__%s_H_" % ns.upper()
		order = emit_order(self.model, self.reach, package)
		enums = [self.model.types[q] for q in order if self.model.types[q].kind == "enum"]
		types = [self.model.types[q] for q in order if self.model.types[q].kind != "enum"]
		ifaces = sorted(ifaces, key=lambda d: d.name)
		out = ["/*\n"
		       " * \\brief  %s AIDL (version %d): types and codecs\n"
		       " * \\author Ivan Loskutov\n"
		       " * \\date   2026-09-27\n"
		       " *\n"
		       " * GENERATED by tool/aidl_gen.py from aidl/radio of the project\n"
		       " * 'android_binder', the AIDL of Android's radio HAL -- do not edit.\n"
		       " * Only the manifest's methods and the types they reach are emitted.\n"
		       " */\n\n"
		       "/*\n"
		       " * SPDX-License-Identifier: Apache-2.0\n"
		       " */\n\n"
		       "#ifndef %s\n#define %s\n\n#include <radio_aidl/types.h>\n" % (package, self.model.version, guard, guard)]
		for p in sorted(deps):
			out.append("#include <radio_aidl/%s.h>\n" % namespace(p))
		if enums:
			out.append("\nnamespace Radio_aidl { namespace %s {\n\n%s\n} }\n"
			           % (ns, "\n".join(self.enum(d) for d in enums)))
			out.append("\nnamespace Radio_aidl {\n\n%s\n}\n" % "".join(self.enum_codec(d) for d in enums))
		body = [self.union(d) if d.kind == "union" else self.parcelable(d) for d in types]
		body += [self.interface(d) for d in ifaces]
		if body:
			out.append("\nnamespace Radio_aidl { namespace %s {\n\n%s\n} }\n" % (ns, "\n\n".join(body)))
		out.append("\n#endif /* %s */\n" % guard)
		return "".join(out)


def generate(model, man):
	"""{file name: header text}"""
	return Emitter(model, man).files()


#
# Host-test support (not installed): value filling, comparison and
# re-encoding of every generated type and listed method
#

class Test_emitter(Emitter):

	def fill_eq(self, d):
		t = self.qual(d)
		if d.kind == "enum":
			vals = ", ".join("%s::%s" % (t, ident(n)) for n, _ in d.values)
			return ("inline void fill(%s &v, unsigned s)\n{\n"
			        "\tstatic %s const vals[] = { %s };\n"
			        "\tv = vals[s %% (sizeof(vals) / sizeof(vals[0]))];\n}\n\n"
			        "inline bool equal(%s a, %s b) { return a == b; }\n" % (t, t, vals, t, t))
		members = [ident(f.name, MEMBER_RESERVED) for f in d.fields]
		if d.kind == "union":
			fills = "\n".join("\tcase %d: v.tag = %s::Tag::%s; fill(v.%s, s + 1); break;" % (i, t, m, m)
			                   for i, m in enumerate(members))
			eqs = "\n".join("\tcase %s::Tag::%s: return equal(a.%s, b.%s);" % (t, m, m, m) for m in members)
			return ("inline void fill(%s &v, unsigned s)\n{\n\tswitch (s %% %d) {\n%s\n\t}\n}\n\n"
			        "inline bool equal(%s const &a, %s const &b)\n{\n"
			        "\tif (a.tag != b.tag) return false;\n\tswitch (a.tag) {\n%s\n\t}\n\treturn false;\n}\n"
			        % (t, len(members), fills, t, t, eqs))
		fills = "".join("\tfill(v.%s, s + %d);\n" % (m, i) for i, m in enumerate(members))
		eqs = "".join("\n\t    && equal(a.%s, b.%s)" % (m, m) for m in members)
		return ("inline void fill(%s &v, unsigned s)\n{\n%s}\n\n"
		        "inline bool equal(%s const &a, %s const &b)\n{\n\treturn true%s;\n}\n"
		        % (t, fills, t, t, eqs))

	def reencoder(self, d):
		"""callback interface: handler re-encoding every listed method"""
		s = short(d.name)
		ns = "::Radio_aidl::%s::" % namespace(d.package)
		byname = {m.name: m for m in d.methods}
		ovr = []
		for n in self.man.interfaces[d.qname]:
			m = byname[n]
			key = d.qname + "." + m.name + "."
			ps = ", ".join(self.param(d, a, key + a.name, "callback") for a in m.args)
			args = ", ".join(["out"] + [ident(a.name) for a in m.args])
			ovr.append("\tvoid %s(%s) override\n\t{\n\t\tdecoded = true;\n"
			           "\t\tencoded = %s%s::encode_%s(%s);\n\t}\n" % (ident(m.name), ps, ns, d.name, m.name, args))
		return ("struct Reencode_%s : %s%s_handler\n{\n"
		        "\tAParcel &out;\n\tbool decoded = false, encoded = false, failed = false;\n\n"
		        "\tReencode_%s(AParcel &out) : out(out) { }\n\n%s"
		        "\tvoid decode_error(uint32_t, char const *) override { failed = true; }\n};\n"
		        % (s, ns, d.name, s, "\n".join(ovr) + ("\n" if ovr else "")))

	def request_case(self, d, m):
		key = d.qname + "." + m.name + "."
		ns = "::Radio_aidl::%s::" % namespace(d.package)
		if any(self.cxx(d, a.type, key + a.name, "request") == "binder" for a in m.args):
			return ""
		locs, conds, args = "", [], ["out"]
		for a in m.args:
			c = self.cxx(d, a.type, key + a.name, "callback")
			locs += "\t\t%s a_%s { };\n" % (c, a.name)
			conds.append("!::Radio_aidl::get(in, a_%s)" % a.name)
			req = self.cxx(d, a.type, key + a.name, "request")
			args.append(("a_%s.null ? nullptr : a_%s.buf" % (a.name, a.name)) if req == "char const *"
			            else "a_" + a.name)
		cond = ("\t\tif (%s) return Result::DECODE_ERROR;\n" % " || ".join(conds)) if conds else ""
		return ("\tcase %s%s::%s: {\n%s%s"
		        "\t\treturn %s%s::encode_%s(%s) ? Result::OK : Result::ENCODE_ERROR;\n\t}\n"
		        % (ns, d.name, ident(m.name), locs, cond, ns, d.name, m.name, ", ".join(args)))

	def reencode_router(self, ifaces):
		out = []
		for d in ifaces:
			ns = "::Radio_aidl::%s::" % namespace(d.package)
			if d.qname in self.man.callbacks:
				s = short(d.name)
				out.append("\tif (!strcmp(iface, \"%s\")) {\n"
				           "\t\tReencode_%s h(out);\n"
				           "\t\tif (!%sdispatch_%s(code, in, h)) return Result::UNKNOWN_CODE;\n"
				           "\t\tif (h.failed) return Result::DECODE_ERROR;\n"
				           "\t\tif (!h.decoded) return Result::NOT_LISTED;\n"
				           "\t\treturn h.encoded ? Result::OK : Result::ENCODE_ERROR;\n\t}\n"
				           % (d.qname, s, ns, s))
			else:
				byname = {m.name: m for m in d.methods}
				cases = "".join(self.request_case(d, byname[n]) for n in self.man.interfaces[d.qname])
				out.append("\tif (!strcmp(iface, \"%s\")) {\n"
				           "\t\tif (!%s%s::method(code)) return Result::UNKNOWN_CODE;\n"
				           "\t\tswitch (code) {\n%s\t\tdefault: break;\n\t\t}\n"
				           "\t\treturn Result::NOT_LISTED;\n\t}\n"
				           % (d.qname, ns, d.name, "".join("\t" + l + "\n" for l in cases.splitlines())))
		return ("enum class Result { OK, NOT_LISTED, UNKNOWN_CODE, UNKNOWN_INTERFACE, DECODE_ERROR, ENCODE_ERROR };\n\n"
		        "/**\n * Decode a transaction of interface 'iface' (qualified name) and\n"
		        " * re-encode it with the generated encoder into 'out'\n */\n"
		        "inline Result reencode(char const *iface, uint32_t code, AParcel const &in, AParcel &out)\n{\n"
		        "%s\treturn Result::UNKNOWN_INTERFACE;\n}\n" % "".join(out))

	def test_support(self):
		pkgs = sorted({self.model.types[q].package for q in self.reach} |
		              {self.model.types[q].package for q in self.man.interfaces})
		types = []
		for p in pkgs:
			types += [self.model.types[q] for q in emit_order(self.model, self.reach, p)]
		ifaces = sorted((self.model.types[q] for q in self.man.interfaces), key=lambda d: d.qname)
		decls = "".join("void fill(%s &, unsigned);\nbool equal(%s%s, %s%s);\n"
		                % (self.qual(d), self.qual(d), "" if d.kind == "enum" else " const &",
		                   self.qual(d), "" if d.kind == "enum" else " const &") for d in types)
		each = "".join("\tf((%s *)nullptr, \"%s\");\n" % (self.qual(d), d.qname)
		               for d in types if d.kind != "enum")
		return (TEST_SUPPORT_HEAD % "".join('#include <radio_aidl/%s.h>\n' % namespace(p) for p in pkgs)
		        + decls + TEST_SUPPORT_GENERIC
		        + "\n".join(self.fill_eq(d) for d in types)
		        + "\n/**\n * Call f((T *)nullptr, name) for every generated parcelable and union\n */\n"
		        "template <typename F>\ninline void for_each_type(F const &f)\n{\n%s}\n\n" % each
		        + "\n".join(self.reencoder(d) for d in ifaces if d.qname in self.man.callbacks)
		        + "\n" + self.reencode_router(ifaces)
		        + "\n}\n\n#endif /* _RADIO_AIDL_TEST_GEN_H_ */\n")


TEST_SUPPORT_HEAD = """/*
 * GENERATED by tool/aidl_gen.py --test-support -- host tests only
 */

#ifndef _RADIO_AIDL_TEST_GEN_H_
#define _RADIO_AIDL_TEST_GEN_H_

#include <stdio.h>
#include <string.h>
%s
namespace Radio_aidl_test {

using namespace Radio_aidl;

"""

TEST_SUPPORT_GENERIC = """
inline void fill(int32_t &v, unsigned s)  { v = int32_t(s * 7919u) - 1000; }
inline void fill(int64_t &v, unsigned s)  { v = int64_t(s) * 0x100000001ll - 5; }
inline void fill(bool &v, unsigned s)     { v = s & 1; }
inline void fill(uint8_t &v, unsigned s)  { v = uint8_t(s * 37u + 200u); }
inline void fill(char16_t &v, unsigned s) { v = char16_t(0x41 + s % 26); }

template <unsigned C>
inline void fill(Str_n<C> &v, unsigned s)
{
	if (s % 5 == 4) { v.set(nullptr); return; }
	char buf[64];
	snprintf(buf, sizeof(buf), s % 3 ? "s%u" : "\xc3\xa4-%u-long-enough", s);
	v.set(buf);
}

template <typename T, unsigned N>
inline void fill(Vec<T, N> &v, unsigned s)
{
	v = Vec<T, N>();
	if (s % 7 == 6) { v.null = true; return; }
	unsigned const n = (s % 3) < N ? (s % 3) : N;
	for (unsigned i = 0; i < n; i++) fill(v.items[i], s + i + 1);
	v.count = n;
}

template <typename T>
inline void fill(Opt<T> &v, unsigned s)
{
	v.present = s & 1;
	if (v.present) fill(v.value, s + 1);
}

inline bool equal(int32_t a, int32_t b)   { return a == b; }
inline bool equal(int64_t a, int64_t b)   { return a == b; }
inline bool equal(bool a, bool b)         { return a == b; }
inline bool equal(uint8_t a, uint8_t b)   { return a == b; }
inline bool equal(char16_t a, char16_t b) { return a == b; }

template <unsigned C>
inline bool equal(Str_n<C> const &a, Str_n<C> const &b)
{
	return a.null == b.null && a.len == b.len && !memcmp(a.buf, b.buf, a.len);
}

template <typename T, unsigned N>
inline bool equal(Vec<T, N> const &a, Vec<T, N> const &b)
{
	if (a.null != b.null || a.count != b.count) return false;
	for (unsigned i = 0; i < a.count; i++) if (!equal(a.items[i], b.items[i])) return false;
	return true;
}

template <typename T>
inline bool equal(Opt<T> const &a, Opt<T> const &b)
{
	return a.present == b.present && (!a.present || equal(a.value, b.value));
}

"""


def main(argv):
	ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
	ap.add_argument("--aidl", required=True, help="tree of <package>/ AIDL directories")
	ap.add_argument("--manifest", required=True)
	ap.add_argument("--out", help="output directory (include/radio_aidl)")
	ap.add_argument("--check", action="store_true",
	                help="only compare --out with what would be generated")
	ap.add_argument("--test-support", help="also write the host-test support header")
	ap.add_argument("--version", type=int, default=1)
	a = ap.parse_args(argv)
	if not a.out and not a.test_support:
		ap.error("--out or --test-support required")
	try:
		model = load_tree(a.aidl, a.version)
		with open(a.manifest) as f:
			man = parse_manifest(f.read(), a.manifest)
		files = generate(model, man) if a.out else {}
		support = Test_emitter(model, man).test_support() if a.test_support else None
	except Aidl_error as e:
		print("aidl_gen: %s" % e, file=sys.stderr)
		return 1
	if a.check:
		stale = []
		for name, text in sorted(files.items()):
			path = os.path.join(a.out, name)
			if not os.path.exists(path) or open(path).read() != text:
				stale.append(path)
		for path in stale:
			print("aidl_gen: %s is not up to date (regenerate, see aidl/README)" % path,
			      file=sys.stderr)
		if stale:
			return 1
	elif a.out:
		os.makedirs(a.out, exist_ok=True)
		for name, text in sorted(files.items()):
			with open(os.path.join(a.out, name), "w") as f:
				f.write(text)
			print("%s: %d bytes" % (os.path.join(a.out, name), len(text)))
	if support is not None:
		with open(a.test_support, "w") as f:
			f.write(support)
	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
