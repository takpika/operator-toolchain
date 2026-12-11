// liboperator-objc: the Objective-C runtime of a WebAssembly program built against `objc headers`, compiled for
// GNUstep's 1.9 ABI (-fobjc-runtime=gnustep-1.9, added by entry.cpp). iOS's objects are handles the app keeps, and
// each message to one goes to the app as one request on /dev/objc (ObjCBridge+iOS.m), its arguments taken by the types
// clang wrote into the selector. A handle N is the odd value 2N+1, never a pointer into the program's memory; an
// @"..." literal is clang's constant string struct, sent as its text. The program's own classes (subclasses of
// NSObject) and blocks live here: iOS calls them (a delegate, a target, a completion block) through stand-ins the app
// makes, each call coming to the program in place of a reply it waits for (ask, answerCallback).
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct { const char *name; const char *types; } Selector;
typedef struct { void *isa; const char *text; unsigned length; } ConstantString;
/// The slot objc_msg_lookup_sender answers with: clang calls what is at offset 16.
typedef struct { void *owner; void *cached; const char *types; int version; void *method; } Slot;

// Clang points @"..." literals' isa here: its address tells one apart.
void *_OBJC_CLASS_NSConstantString[8];

extern const char *const operator_objc_trampoline_keys[];
extern void *const operator_objc_trampolines[];
extern const int operator_objc_trampoline_count;

static void fail(const char *message) {
    fprintf(stderr, "objc: %s\n", message);
    exit(70);
}

// MARK: JSON, enough for the requests and replies

typedef struct { char *text; size_t length, capacity; } Text;

static void put(Text *t, const char *s, size_t n) {
    if (t->length + n + 1 > t->capacity) {
        t->capacity = (t->length + n + 1) * 2;
        t->text = realloc(t->text, t->capacity);
    }
    memcpy(t->text + t->length, s, n);
    t->length += n;
    t->text[t->length] = 0;
}
static void puts_(Text *t, const char *s) { put(t, s, strlen(s)); }
static void putString(Text *t, const char *s, size_t n) {
    puts_(t, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char escape[8];
        if (c == '"' || c == '\\') { escape[0] = '\\'; escape[1] = (char)c; put(t, escape, 2); }
        else if (c < 0x20) { snprintf(escape, sizeof escape, "\\u%04x", c); puts_(t, escape); }
        else put(t, (const char *)&s[i], 1);
    }
    puts_(t, "\"");
}
static void putNumber(Text *t, double v) { char b[40]; snprintf(b, sizeof b, "%.17g", v); puts_(t, b); }
static void putInteger(Text *t, long long v) { char b[32]; snprintf(b, sizeof b, "%lld", v); puts_(t, b); }

typedef struct Value Value;
struct Value {
    enum { NUL, BOOLEAN, NUMBER, STRING, ARRAY, OBJECT } kind;
    double number;
    char *string;            // STRING, or OBJECT member key
    Value *items;            // ARRAY elements / OBJECT members (each with .string = key, value in .items[0])
    int count;
};

static const char *skipSpace(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++; return p; }

static const char *parseValue(const char *p, Value *out);

static const char *parseString(const char *p, char **out) {
    Text t = {0};
    p++;
    while (*p && *p != '"') {
        if (*p == '\\') {
            p++;
            char c = *p++;
            if (c == 'n') put(&t, "\n", 1); else if (c == 't') put(&t, "\t", 1); else if (c == 'r') put(&t, "\r", 1);
            else if (c == 'b') put(&t, "\b", 1); else if (c == 'f') put(&t, "\f", 1);
            else if (c == 'u') {
                unsigned code = (unsigned)strtoul((char[]){p[0], p[1], p[2], p[3], 0}, NULL, 16);
                p += 4;
                if (code >= 0xd800 && code < 0xdc00 && p[0] == '\\' && p[1] == 'u') {
                    unsigned low = (unsigned)strtoul((char[]){p[2], p[3], p[4], p[5], 0}, NULL, 16);
                    p += 6;
                    code = 0x10000 + ((code - 0xd800) << 10) + (low - 0xdc00);
                }
                char b[4]; int n;
                if (code < 0x80) { b[0] = (char)code; n = 1; }
                else if (code < 0x800) { b[0] = (char)(0xc0 | code >> 6); b[1] = (char)(0x80 | (code & 0x3f)); n = 2; }
                else if (code < 0x10000) { b[0] = (char)(0xe0 | code >> 12); b[1] = (char)(0x80 | (code >> 6 & 0x3f)); b[2] = (char)(0x80 | (code & 0x3f)); n = 3; }
                else { b[0] = (char)(0xf0 | code >> 18); b[1] = (char)(0x80 | (code >> 12 & 0x3f)); b[2] = (char)(0x80 | (code >> 6 & 0x3f)); b[3] = (char)(0x80 | (code & 0x3f)); n = 4; }
                put(&t, b, n);
            } else put(&t, &c, 1);
        } else put(&t, p++, 1);
    }
    *out = t.text ? t.text : strdup("");
    return *p ? p + 1 : p;
}

static const char *parseValue(const char *p, Value *out) {
    memset(out, 0, sizeof *out);
    p = skipSpace(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        out->kind = *p == '{' ? OBJECT : ARRAY;
        p = skipSpace(p + 1);
        while (*p && *p != close) {
            out->items = realloc(out->items, sizeof(Value) * (out->count + 1));
            Value *item = &out->items[out->count++];
            if (out->kind == OBJECT) {
                char *key;
                p = parseString(skipSpace(p), &key);
                p = skipSpace(p);
                if (*p == ':') p++;
                Value *member = malloc(sizeof(Value));
                p = parseValue(p, member);
                memset(item, 0, sizeof *item);
                item->string = key;
                item->items = member;
                item->count = 1;
            } else {
                p = parseValue(p, item);
            }
            p = skipSpace(p);
            if (*p == ',') p = skipSpace(p + 1);
        }
        return *p ? p + 1 : p;
    }
    if (*p == '"') { out->kind = STRING; return parseString(p, &out->string); }
    if (!strncmp(p, "null", 4)) { out->kind = NUL; return p + 4; }
    if (!strncmp(p, "true", 4)) { out->kind = BOOLEAN; out->number = 1; return p + 4; }
    if (!strncmp(p, "false", 5)) { out->kind = BOOLEAN; return p + 5; }
    char *end;
    out->kind = NUMBER;
    out->number = strtod(p, &end);
    return end;
}

static Value *member(Value *object, const char *key) {
    if (!object || object->kind != OBJECT) return NULL;
    for (int i = 0; i < object->count; i++)
        if (!strcmp(object->items[i].string, key)) return object->items[i].items;
    return NULL;
}

// MARK: The app

static char *transact(const char *request, size_t length) {
    static int device = -1;
    if (device < 0) {
        device = open("/dev/objc", O_RDWR);
        if (device < 0) fail("iOS's own APIs are not reachable from here (/dev/objc)");
    }
    if (write(device, request, length) != (ssize_t)length) fail("the request did not go through");
    Text reply = {0};
    char buffer[4096];
    for (;;) {
        ssize_t n = read(device, buffer, sizeof buffer);
        if (n <= 0) break;
        put(&reply, buffer, (size_t)n);
        if (buffer[n - 1] == '\n') break;
    }
    if (!reply.text) fail("no reply");
    return reply.text;
}

static void answerCallback(Value *call, Text *answer);

/// Sends a request and gives its reply. iOS may call the program's objects before it comes (a delegate, a target, a
/// block): each call comes instead of the reply, and is answered ({"op":"return"}) before waiting on.
static Value ask(Text *request) {
    char *reply = transact(request->text, request->length);
    free(request->text);
    Value value;
    for (;;) {
        parseValue(reply, &value);
        free(reply);
        Value *call = member(&value, "cb");
        if (!call) break;
        Text answer = {0};
        answerCallback(call, &answer);
        reply = transact(answer.text, answer.length);
        free(answer.text);
    }
    Value *error = member(&value, "error");
    if (error && error->kind == STRING) fail(error->string);
    return value;
}

// MARK: Objects

static int isHandle(const void *object) { return ((uintptr_t)object & 1) != 0; }
static void *handleObject(double n) { return n > 0 ? (void *)(uintptr_t)((uintptr_t)n * 2 + 1) : NULL; }

static void putObject(Text *t, const void *object);
static void *objectFromValue(Value *v);
void *objc_lookup_class(const char *name, ...);

// MARK: Types (as clang wrote them, for wasm32)

static const char *skipQualifiers(const char *t) { while (*t && strchr("rnNoORV", *t)) t++; return t; }

/// A pointer to a struct the program can't see into (CGContextRef, CGImageRef: ^{CGContext=}): only a handle, from a C
/// function or a method, can be one, so it goes to iOS and back as that handle.
static int isOpaquePointer(const char *t) {
    if (t[0] != '^' || t[1] != '{') return 0;
    const char *equals = strchr(t, '=');
    return equals && equals[1] == '}';
}

/// The end of one type in an encoding (after any offset digits).
static const char *typeEnd(const char *t) {
    t = skipQualifiers(t);
    if (*t == '{' || *t == '(' || *t == '[') {
        char open = *t, close = open == '{' ? '}' : open == '(' ? ')' : ']';
        int depth = 0;
        do { if (*t == open) depth++; else if (*t == close) depth--; t++; } while (*t && depth);
    } else if (*t == '^') {
        t = typeEnd(t + 1);
    } else if (*t == '@' && t[1] == '"') {
        t = strchr(t + 2, '"');
        t = t ? t + 1 : t + 2;
    } else if (*t == '@' && t[1] == '?') {
        t += 2;
    } else if (*t) {
        t++;
    }
    while (*t >= '0' && *t <= '9') t++;
    return t;
}

static size_t scalarSize(char c) {
    switch (c) {
        case 'c': case 'C': case 'B': return 1;
        case 's': case 'S': return 2;
        case 'q': case 'Q': case 'd': return 8;
        default: return 4;   // i I l L f * ^ @ # :  (wasm32)
    }
}

/// A struct's scalar members, in order: their encodings' first characters.
static int scalars(const char *t, char *out, int max) {
    t = skipQualifiers(t);
    if (*t != '{') { if (max > 0) out[0] = *t; return 1; }
    const char *p = strchr(t, '=');
    if (!p) return 0;
    p++;
    int n = 0;
    while (*p && *p != '}') {
        const char *end = typeEnd(p);
        char one[256];
        size_t length = (size_t)(end - p) < sizeof one - 1 ? (size_t)(end - p) : sizeof one - 1;
        memcpy(one, p, length);
        one[length] = 0;
        n += scalars(one, out + n, max - n);
        p = end;
    }
    return n;
}

/// How a type is passed in WebAssembly: i (i32), j (i64), f (f32), d (f64), or p (a struct, by pointer).
static char lowered(const char *t) {
    t = skipQualifiers(t);
    if (*t == '{') {
        char members[64];
        int n = scalars(t, members, 64);
        return n == 1 ? lowered((char[]){members[0], 0}) : 'p';
    }
    switch (*t) {
        case 'q': case 'Q': return 'j';
        case 'f': return 'f';
        case 'd': return 'd';
        default: return 'i';
    }
}

/// Puts a struct's members (laid out for wasm32 at `base`) as an array of numbers.
static void putStruct(Text *t, const char *type, const char *base) {
    char members[64];
    int n = scalars(type, members, 64);
    size_t offset = 0;
    puts_(t, "{\"v\":[");
    for (int i = 0; i < n; i++) {
        size_t size = scalarSize(members[i]);
        offset = (offset + size - 1) / size * size;
        const char *at = base + offset;
        double v;
        switch (members[i]) {
            case 'c': v = *(const signed char *)at; break;
            case 'C': case 'B': v = *(const unsigned char *)at; break;
            case 's': v = *(const short *)at; break;
            case 'S': v = *(const unsigned short *)at; break;
            case 'q': v = (double)*(const long long *)at; break;
            case 'Q': v = (double)*(const unsigned long long *)at; break;
            case 'f': v = *(const float *)at; break;
            case 'd': v = *(const double *)at; break;
            case 'I': case 'L': v = *(const unsigned *)at; break;
            default: v = *(const int *)at; break;
        }
        if (i) puts_(t, ",");
        putNumber(t, v);
        offset += size;
    }
    puts_(t, "]}");
}

static void storeStruct(const char *type, char *base, Value *values) {
    char members[64];
    int n = scalars(type, members, 64);
    size_t offset = 0;
    for (int i = 0; i < n; i++) {
        size_t size = scalarSize(members[i]);
        offset = (offset + size - 1) / size * size;
        double v = values && values->kind == ARRAY && i < values->count ? values->items[i].number : 0;
        char *at = base + offset;
        switch (members[i]) {
            case 'c': case 'C': case 'B': *(char *)at = (char)v; break;
            case 's': case 'S': *(short *)at = (short)v; break;
            case 'q': case 'Q': *(long long *)at = (long long)v; break;
            case 'f': *(float *)at = (float)v; break;
            case 'd': *(double *)at = v; break;
            default: *(int *)at = (int)(long long)v; break;
        }
        offset += size;
    }
}

/// A struct's size in the program (wasm32), its members aligned to their sizes.
static size_t structSize(const char *type) {
    char members[64];
    int n = scalars(type, members, 64);
    size_t offset = 0, largest = 1;
    for (int i = 0; i < n; i++) {
        size_t size = scalarSize(members[i]);
        offset = (offset + size - 1) / size * size + size;
        if (size > largest) largest = size;
    }
    return (offset + largest - 1) / largest * largest;
}

// MARK: The program's own classes

// What clang writes for each class, category and protocol of the program (GNUstep's 1.9 ABI, 32-bit fields), given
// to __objc_exec_class module by module before main. A class of the program is a subclass of NSObject: its objects
// live in the program, and iOS sees each through a stand-in the app makes (OperatorListener), which passes iOS's calls
// on to the program's methods (answerCallback). NSObject's part (alloc, init, respondsToSelector:...) is done here.
typedef struct { const char *name; const char *types; void *imp; } Method;
typedef struct MethodList { struct MethodList *next; int count; Method methods[]; } MethodList;
typedef struct { const char *name; const char *type; int offset; } Ivar;
typedef struct { int count; Ivar ivars[]; } IvarList;
typedef struct ProtocolList ProtocolList;
typedef struct { void *isa; const char *name; ProtocolList *parents; } ProgramProtocol;
struct ProtocolList { ProtocolList *next; int count; ProgramProtocol *list[]; };
typedef struct ObjCClass ObjCClass;
struct ObjCClass {
    ObjCClass *isa;     // the metaclass (a metaclass's is null)
    ObjCClass *super;   // its superclass's name until resolved; then the program's superclass, or null for NSObject
    const char *name;
    long version;
    unsigned long info;
    long size;          // negative: the size of its own instance variables
    IvarList *ivars;
    MethodList *methods;
    void *dtable, *subclasses, *sibling;
    ProtocolList *protocols;
    void *gc;
    long abi;
    int **ivarOffsets;  // where the code reads each instance variable's offset
    void *properties;
    long strong, weak;
};
typedef struct { const char *name; const char *className; MethodList *instanceMethods, *classMethods; ProtocolList *protocols; } Category;
typedef struct { unsigned long selectorCount; Selector *selectors; unsigned short classCount, categoryCount; void *definitions[]; } Symtab;
typedef struct { unsigned long version, size; const char *file; Symtab *symtab; } Module;

typedef struct { ObjCClass *cls; const char *iosSuper; int resolved; } Known;
static Known *Classes;
static int ClassCount;
static Category **Categories;
static int CategoryCount;
static int Unresolved;

void __objc_exec_class(void *argument, ...) {
    Module *module = argument;
    Symtab *symtab = module ? module->symtab : NULL;
    if (!symtab) return;
    for (int i = 0; i < symtab->classCount; i++) {
        Classes = realloc(Classes, sizeof(Known) * (ClassCount + 1));
        Classes[ClassCount++] = (Known){ symtab->definitions[i], NULL, 0 };
    }
    for (int i = 0; i < symtab->categoryCount; i++) {
        Categories = realloc(Categories, sizeof(Category *) * (CategoryCount + 1));
        Categories[CategoryCount++] = symtab->definitions[symtab->classCount + i];
    }
    Unresolved = 1;
}

static Known *knownNamed(const char *name) {
    for (int i = 0; i < ClassCount; i++) if (!strcmp(Classes[i].cls->name, name)) return &Classes[i];
    return NULL;
}

/// Its superclass found (the program's, or iOS's by name), and its instance variables placed after the superclass's.
static void resolveClass(Known *known) {
    if (known->resolved) return;
    known->resolved = 1;
    ObjCClass *cls = known->cls;
    const char *superName = (const char *)cls->super;
    Known *super = superName ? knownNamed(superName) : NULL;
    long start = 4;   // NSObject's isa
    if (super) {
        resolveClass(super);
        cls->super = super->cls;
        cls->isa->super = super->cls->isa;
        known->iosSuper = super->iosSuper;
        start = super->cls->size;
    } else {
        known->iosSuper = superName;
        cls->super = NULL;
        cls->isa->super = NULL;
    }
    start = (start + 7) / 8 * 8;
    long own = cls->size < 0 ? -cls->size : cls->size;
    for (int i = 0; cls->ivars && i < cls->ivars->count; i++) {
        cls->ivars->ivars[i].offset += (int)start;
        if (cls->ivarOffsets && cls->ivarOffsets[i]) *cls->ivarOffsets[i] += (int)start;
    }
    cls->size = start + own;
}

static void attach(MethodList **head, MethodList *list) {
    if (!list || list->count <= 0) return;
    list->next = *head;
    *head = list;
}

static void resolveAll(void) {
    if (!Unresolved) return;
    Unresolved = 0;
    for (int i = 0; i < ClassCount; i++) resolveClass(&Classes[i]);
    // Categories of the program's classes (one of iOS's classes can't take methods from the program).
    for (int i = 0; i < CategoryCount; i++) {
        Category *category = Categories[i];
        Known *known = category ? knownNamed(category->className) : NULL;
        if (!known) continue;
        attach(&known->cls->methods, category->instanceMethods);
        attach(&known->cls->isa->methods, category->classMethods);
        if (category->protocols && category->protocols->count) {
            category->protocols->next = known->cls->protocols;
            known->cls->protocols = category->protocols;
        }
        Categories[i] = NULL;
    }
}

/// The class whose methods an object of the program's has (a metaclass for a class), or null for any other object.
static ObjCClass *programClassOf(const void *object) {
    if (!object || isHandle(object) || !ClassCount) return NULL;
    resolveAll();
    for (int i = 0; i < ClassCount; i++) if (object == Classes[i].cls) return Classes[i].cls->isa;
    const void *isa = *(void *const *)object;
    for (int i = 0; i < ClassCount; i++) if (isa == Classes[i].cls) return Classes[i].cls;
    return NULL;
}

static int isProgramClass(const void *object) {
    for (int i = 0; i < ClassCount; i++) if (object == Classes[i].cls) return 1;
    return 0;
}

static Known *knownFor(const ObjCClass *cls) {
    for (int i = 0; i < ClassCount; i++) if (Classes[i].cls == cls || Classes[i].cls->isa == cls) return &Classes[i];
    return NULL;
}

static const Method *findMethod(const ObjCClass *cls, const char *name) {
    for (; cls; cls = cls->super)
        for (MethodList *list = cls->methods; list; list = list->next)
            for (int i = 0; i < list->count; i++)
                if (list->methods[i].name && !strcmp(list->methods[i].name, name)) return &list->methods[i];
    return NULL;
}

static int conformsTo(ProtocolList *list, const char *name) {
    for (; list; list = list->next)
        for (int i = 0; i < list->count; i++) {
            ProgramProtocol *protocol = list->list[i];
            if (protocol && (!strcmp(protocol->name, name) || conformsTo(protocol->parents, name))) return 1;
        }
    return 0;
}

// NSObject's methods for the program's objects and classes.
static void *builtinAlloc(void *self, const Selector *cmd) {
    (void)cmd;
    if (!isProgramClass(self)) return self;
    ObjCClass *cls = self;
    void **object = calloc(1, cls->size > 4 ? (size_t)cls->size : 4);
    object[0] = cls;
    return object;
}
static void *builtinAllocWithZone(void *self, const Selector *cmd, void *zone) { (void)zone; return builtinAlloc(self, cmd); }
static void *builtinNew(void *self, const Selector *cmd) {
    static const Selector init = { "init", "@8@0:4" };
    void *object = builtinAlloc(self, cmd);
    const Method *method = object != self ? findMethod(*(ObjCClass **)object, "init") : NULL;
    return method ? ((void *(*)(void *, const Selector *))method->imp)(object, &init) : object;
}
static void *builtinSelf(void *self, const Selector *cmd) { (void)cmd; return self; }
static void builtinNothing(void *self, const Selector *cmd) { (void)self; (void)cmd; }
static void *builtinClass(void *self, const Selector *cmd) { (void)cmd; return isProgramClass(self) ? self : *(void **)self; }
static void *builtinSuperclass(void *self, const Selector *cmd) {
    (void)cmd;
    ObjCClass *cls = isProgramClass(self) ? self : *(ObjCClass **)self;
    if (cls->super) return cls->super;
    Known *known = knownFor(cls);
    return known && known->iosSuper ? objc_lookup_class(known->iosSuper) : NULL;
}
static void *builtinNil(void *self, const Selector *cmd) { (void)self; (void)cmd; return NULL; }
static int builtinResponds(void *self, const Selector *cmd, const Selector *selector);
static int builtinIsKind(void *self, const Selector *cmd, void *other) {
    (void)cmd;
    ObjCClass *cls = isProgramClass(self) ? self : *(ObjCClass **)self;
    for (ObjCClass *c = cls; c; c = c->super) if (c == other) return 1;
    // One of iOS's classes: NSObject (or what the program's classes say they come from).
    Known *known = knownFor(cls);
    return other && isHandle(other) && known && known->iosSuper && objc_lookup_class(known->iosSuper) == other;
}
static int builtinIsMember(void *self, const Selector *cmd, void *other) { (void)cmd; return builtinClass(self, NULL) == other; }
static int builtinConforms(void *self, const Selector *cmd, const ProgramProtocol *protocol) {
    (void)cmd;
    if (!protocol || isHandle(protocol)) return 0;
    for (ObjCClass *c = isProgramClass(self) ? self : *(ObjCClass **)self; c; c = c->super)
        if (conformsTo(c->protocols, protocol->name)) return 1;
    return 0;
}
static int builtinIsEqual(void *self, const Selector *cmd, void *other) { (void)cmd; return self == other; }
static int builtinHash(void *self, const Selector *cmd) { (void)cmd; return (int)(uintptr_t)self; }

static void *builtin(const char *name) {
    static const struct { const char *name; void *imp; } table[] = {
        { "alloc", (void *)builtinAlloc }, { "allocWithZone:", (void *)builtinAllocWithZone }, { "new", (void *)builtinNew },
        { "init", (void *)builtinSelf }, { "self", (void *)builtinSelf }, { "retain", (void *)builtinSelf },
        { "autorelease", (void *)builtinSelf }, { "release", (void *)builtinNothing }, { "dealloc", (void *)builtinNothing },
        { "class", (void *)builtinClass }, { "superclass", (void *)builtinSuperclass }, { "zone", (void *)builtinNil },
        { "respondsToSelector:", (void *)builtinResponds }, { "isKindOfClass:", (void *)builtinIsKind },
        { "isMemberOfClass:", (void *)builtinIsMember }, { "conformsToProtocol:", (void *)builtinConforms },
        { "isEqual:", (void *)builtinIsEqual }, { "hash", (void *)builtinHash },
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) if (!strcmp(table[i].name, name)) return table[i].imp;
    return NULL;
}

static int builtinResponds(void *self, const Selector *cmd, const Selector *selector) {
    (void)cmd;
    if (!selector) return 0;
    return findMethod(programClassOf(self), selector->name) || builtin(selector->name);
}

/// A selector for the program, by its name (one per name).
static const Selector *selectorNamed(const char *name, const char *types) {
    static Selector **all;
    static int count;
    for (int i = 0; i < count; i++) if (!strcmp(all[i]->name, name)) return all[i];
    Selector *made = malloc(sizeof *made);
    made->name = strdup(name);
    made->types = types;
    all = realloc(all, sizeof(Selector *) * (count + 1));
    all[count++] = made;
    return made;
}

// MARK: Blocks

// A block literal as clang lays it out (wasm32), copied to the heap when it goes to iOS or is kept (objc_retainBlock):
// iOS calls it later through a block the app makes ({"bk"}), as a method of an object. A block iOS gives the program
// (a completion handler) comes as a handle with its types: the program calls a block made for it here, whose invoke
// sends the call back to iOS ({"op":"callblock"}).
void *_NSConcreteStackBlock[32];
void *_NSConcreteGlobalBlock[32];
void *_NSConcreteMallocBlock[32];

enum {
    BlockNeedsFree = 1 << 24, BlockHasCopyDispose = 1 << 25, BlockIsGlobal = 1 << 28, BlockHasSignature = 1 << 30,
    FieldIsObject = 3, FieldIsBlock = 7, FieldIsByref = 8, ByrefCaller = 128,
    IOSBlockMark = 0x4f504552,   // "OPER" in an iOS block's reserved field
};
typedef struct { unsigned long reserved, size; void *rest[4]; } BlockDescriptor;
typedef struct { void *isa; int flags; int reserved; void *invoke; BlockDescriptor *descriptor; } Block;
typedef struct { Block block; BlockDescriptor descriptor; void *handle; } IOSBlock;
typedef struct Byref { void *isa; struct Byref *forwarding; int flags; int size; void (*copy)(struct Byref *, struct Byref *); void (*dispose)(struct Byref *); } Byref;

static int isBlock(const void *object) {
    if (!object || isHandle(object)) return 0;
    void *isa = *(void *const *)object;
    return isa == _NSConcreteStackBlock || isa == _NSConcreteGlobalBlock || isa == _NSConcreteMallocBlock;
}
static int isIOSBlock(const void *object) { return isBlock(object) && ((const Block *)object)->reserved == IOSBlockMark; }

static const char *blockSignature(const Block *block) {
    if (!(block->flags & BlockHasSignature)) return NULL;
    return (const char *)block->descriptor->rest[block->flags & BlockHasCopyDispose ? 2 : 0];
}

void *_Block_copy(const void *argument) {
    const Block *block = argument;
    if (!block || isHandle(block) || block->flags & (BlockIsGlobal | BlockNeedsFree)) return (void *)block;
    Block *copy = malloc(block->descriptor->size);
    memcpy(copy, block, block->descriptor->size);
    copy->isa = _NSConcreteMallocBlock;
    copy->flags |= BlockNeedsFree;
    if (block->flags & BlockHasCopyDispose) ((void (*)(void *, const void *))block->descriptor->rest[0])(copy, block);
    return copy;
}
void _Block_release(const void *block) { (void)block; }   // kept: iOS may still call it

static Byref *copyByref(Byref *byref) {
    if (byref->forwarding == byref && !(byref->flags & BlockNeedsFree)) {
        Byref *copy = malloc((size_t)byref->size);
        memcpy(copy, byref, (size_t)byref->size);
        copy->flags |= BlockNeedsFree;
        copy->forwarding = copy;
        byref->forwarding = copy;
        if (byref->flags & BlockHasCopyDispose) byref->copy(copy, byref);
    }
    return byref->forwarding;
}
void _Block_object_assign(void *destination, const void *object, const int flags) {
    if (!(flags & ByrefCaller) && (flags & FieldIsByref) == FieldIsByref) { *(void **)destination = copyByref((Byref *)object); return; }
    if ((flags & FieldIsBlock) == FieldIsBlock) { *(void **)destination = _Block_copy(object); return; }
    *(const void **)destination = object;
}
void _Block_object_dispose(const void *object, const int flags) { (void)object; (void)flags; }

/// A block's types as a method's (return, self, _cmd, arguments), as the app makes blocks from: its own "@?" dropped.
static void putBlockTypes(Text *t, const char *signature) {
    const char *afterReturn = typeEnd(signature);
    put(t, signature, (size_t)(afterReturn - signature));
    puts_(t, "@:");
    puts_(t, typeEnd(afterReturn));
}

/// Types from iOS (arm64: long is q) as the program has them (long is 4 bytes): NSInteger is the program's long.
static char *programTypes(const char *types) {
    char *out = strdup(types);
    int quoted = 0;
    for (char *p = out; *p; p++) {
        if (*p == '"') quoted = !quoted;
        else if (!quoted && *p == 'q') *p = 'l';
        else if (!quoted && *p == 'Q') *p = 'L';
    }
    return out;
}

static void *trampoline(const char *types);

static void *blockCopy(void *self, const Selector *cmd) { (void)cmd; return _Block_copy(self); }

/// A block iOS gave, for the program to call ({"h":N,"sig":TYPES}); without its types, only to pass on.
static void *blockFromValue(Value *v) {
    Value *h = member(v, "h"), *signature = member(v, "sig");
    if (!h || !signature || signature->kind != STRING) return objectFromValue(v);
    IOSBlock *made = calloc(1, sizeof *made);
    char *types = programTypes(signature->string);
    made->block.isa = _NSConcreteGlobalBlock;
    made->block.flags = BlockIsGlobal | BlockHasSignature;
    made->block.reserved = IOSBlockMark;
    made->block.invoke = trampoline(types);
    made->block.descriptor = &made->descriptor;
    made->descriptor.size = sizeof *made;
    made->descriptor.rest[0] = types;
    made->handle = handleObject(h->number);
    return made;
}

// operator_block(object, @selector(method:)): a block that calls a method of the program's object.
typedef struct { void *isa; void *target; const Selector *selector; } MethodBlock;
static char MethodBlockClass;

void *operator_block(void *target, const Selector *selector) {
    if (!selector || !findMethod(programClassOf(target), selector->name)) fail("operator_block: the object (one of the program's) has no such method");
    MethodBlock *made = malloc(sizeof *made);
    made->isa = &MethodBlockClass;
    made->target = target;
    made->selector = selector;
    return made;
}

// MARK: Objects that cross

/// The program's objects iOS has been told about (with their methods), so it's told once.
static int firstTime(const void *object) {
    static const void **told;
    static int count;
    for (int i = 0; i < count; i++) if (told[i] == object) return 0;
    told = realloc(told, sizeof(void *) * (count + 1));
    told[count++] = object;
    return 1;
}

static void putProtocols(Text *t, ProtocolList *list, int *first) {
    for (; list; list = list->next)
        for (int i = 0; i < list->count; i++) {
            if (!list->list[i]) continue;
            if (!*first) puts_(t, ",");
            *first = 0;
            putString(t, list->list[i]->name, strlen(list->list[i]->name));
            putProtocols(t, list->list[i]->parents, first);
        }
}

/// An object of the program's: {"p":ADDRESS}, with its class's methods and protocols the first time.
static void putProgramObject(Text *t, const void *object, ObjCClass *cls) {
    puts_(t, "{\"p\":");
    putInteger(t, (long long)(uintptr_t)object);
    if (firstTime(object)) {
        puts_(t, ",\"c\":");
        putString(t, cls->name, strlen(cls->name));
        puts_(t, ",\"sels\":[");
        int first = 1;
        for (ObjCClass *c = cls; c; c = c->super)
            for (MethodList *list = c->methods; list; list = list->next)
                for (int i = 0; i < list->count; i++) {
                    const Method *method = &list->methods[i];
                    if (!method->name || !method->types || findMethod(cls, method->name) != method) continue;   // overridden
                    if (!first) puts_(t, ",");
                    first = 0;
                    puts_(t, "[");
                    putString(t, method->name, strlen(method->name));
                    puts_(t, ",");
                    putString(t, method->types, strlen(method->types));
                    puts_(t, "]");
                }
        puts_(t, "],\"protos\":[");
        first = 1;
        for (ObjCClass *c = isProgramClass(object) ? NULL : cls; c; c = c->super) putProtocols(t, c->protocols, &first);
        puts_(t, "]");
    }
    puts_(t, "}");
}

/// An object as an argument: a handle, a constant string's text, an object or block of the program's, or null.
static void putObject(Text *t, const void *object) {
    if (!object) { puts_(t, "null"); return; }
    if (isHandle(object)) { puts_(t, "{\"h\":"); putInteger(t, (long long)((uintptr_t)object >> 1)); puts_(t, "}"); return; }
    const ConstantString *string = object;
    if (string->isa == (void *)_OBJC_CLASS_NSConstantString) {
        puts_(t, "{\"s\":"); putString(t, string->text, string->length); puts_(t, "}");
        return;
    }
    if (isIOSBlock(object)) { putObject(t, ((const IOSBlock *)object)->handle); return; }
    if (isBlock(object)) {
        Block *copy = _Block_copy(object);
        const char *signature = blockSignature(copy);
        if (!signature) fail("a block without its types can't go to iOS");
        puts_(t, "{\"bk\":{\"p\":");
        putInteger(t, (long long)(uintptr_t)copy);
        puts_(t, ",\"sel\":\"\",\"types\":\"");
        Text types = {0};
        putBlockTypes(&types, signature);
        puts_(t, types.text);   // types have nothing to escape
        free(types.text);
        puts_(t, "\"}}");
        return;
    }
    if (*(void *const *)object == &MethodBlockClass) {
        const MethodBlock *block = object;
        const Method *method = findMethod(programClassOf(block->target), block->selector->name);
        puts_(t, "{\"bk\":{\"p\":");
        putInteger(t, (long long)(uintptr_t)block->target);
        puts_(t, ",\"sel\":");
        putString(t, block->selector->name, strlen(block->selector->name));
        puts_(t, ",\"types\":");
        putString(t, method->types, strlen(method->types));
        puts_(t, "}}");
        return;
    }
    if (*(void *const *)object == (void *)3 || *(void *const *)object == (void *)2) {   // @protocol(X)
        const ProgramProtocol *protocol = object;
        puts_(t, "{\"pr\":"); putString(t, protocol->name, strlen(protocol->name)); puts_(t, "}");
        return;
    }
    ObjCClass *cls = programClassOf(object);
    if (cls && isProgramClass(object)) fail("a class of the program can't be given to iOS (only its objects)");
    if (cls) { putProgramObject(t, object, cls); return; }
    fail("this object can't be sent to iOS (only iOS's objects, @\"...\" literals, and the program's own objects and blocks)");
}

/// An object from a reply: {"h":N} (iOS's), {"p":ADDRESS} (the program's own), or null.
static void *objectFromValue(Value *v) {
    Value *h = member(v, "h"), *p = member(v, "p");
    if (h) return handleObject(h->number);
    if (p) return (void *)(uintptr_t)(uint32_t)p->number;
    return NULL;
}

// MARK: Messages

/// An argument of type `type` (its 64-bit slot) into the request.
static void putArgument(Text *request, const char *type, uint64_t raw, int index, void ***errorOut) {
    type = skipQualifiers(type);
    switch (type[0]) {
        case '@': case '#':
            putObject(request, (const void *)(uintptr_t)(uint32_t)raw);
            break;
        case ':': {
            const Selector *s = (const Selector *)(uintptr_t)(uint32_t)raw;
            if (s) { puts_(request, "{\"s\":"); putString(request, s->name, strlen(s->name)); puts_(request, "}"); }
            else puts_(request, "null");
            break;
        }
        case '*': {
            const char *s = (const char *)(uintptr_t)(uint32_t)raw;
            if (s) { puts_(request, "{\"s\":"); putString(request, s, strlen(s)); puts_(request, "}"); }
            else puts_(request, "null");
            break;
        }
        case '^':
            if (type[1] == '@' && index < 16 && errorOut) { errorOut[index] = (void **)(uintptr_t)(uint32_t)raw; puts_(request, raw ? "{\"err\":1}" : "null"); }
            else if (isOpaquePointer(type) && isHandle((const void *)(uintptr_t)(uint32_t)raw)) putObject(request, (const void *)(uintptr_t)(uint32_t)raw);
            else puts_(request, "null");
            break;
        case '{':
            if (lowered(type) == 'p') putStruct(request, type, (const char *)(uintptr_t)(uint32_t)raw);
            else { char low = lowered(type);
                puts_(request, "{\"v\":[");
                if (low == 'f') { float f; uint32_t b = (uint32_t)raw; memcpy(&f, &b, 4); putNumber(request, f); }
                else if (low == 'd') { double d; memcpy(&d, &raw, 8); putNumber(request, d); }
                else putNumber(request, (double)(int64_t)raw);
                puts_(request, "]}"); }
            break;
        case 'f': { float f; uint32_t b = (uint32_t)raw; memcpy(&f, &b, 4); puts_(request, "{\"n\":"); putNumber(request, f); puts_(request, "}"); break; }
        case 'd': { double d; memcpy(&d, &raw, 8); puts_(request, "{\"n\":"); putNumber(request, d); puts_(request, "}"); break; }
        case 'q': puts_(request, "{\"n\":"); putInteger(request, (long long)raw); puts_(request, "}"); break;
        case 'Q': puts_(request, "{\"n\":"); putNumber(request, (double)raw); puts_(request, "}"); break;
        case 'I': case 'L': case 'C': case 'S':
            puts_(request, "{\"n\":"); putInteger(request, (long long)(uint32_t)raw); puts_(request, "}"); break;
        case 'B': puts_(request, "{\"n\":"); putInteger(request, (uint32_t)raw & 0xff ? 1 : 0); puts_(request, "}"); break;
        case 'c': puts_(request, "{\"n\":"); putInteger(request, (signed char)raw); puts_(request, "}"); break;
        case 's': puts_(request, "{\"n\":"); putInteger(request, (short)raw); puts_(request, "}"); break;
        default: puts_(request, "{\"n\":"); putInteger(request, (int32_t)raw); puts_(request, "}"); break;
    }
}

/// A reply's result ({"r":...}) written as `returnType` where it goes.
static void storeResult(Value *reply, const char *returnType, void *result, void *sret) {
    Value *r = member(reply, "r");
    if (sret) { storeStruct(returnType, sret, r ? member(r, "v") : NULL); return; }
    if (!result) return;
    Value *n = r ? member(r, "n") : NULL, *s = r ? member(r, "s") : NULL, *v = r ? member(r, "v") : NULL;
    switch (returnType[0]) {
        case '@': *(void **)result = returnType[1] == '?' ? blockFromValue(r) : objectFromValue(r); break;
        case '#': *(void **)result = objectFromValue(r); break;
        case '^': *(void **)result = objectFromValue(r); break;   // an opaque struct's (isOpaquePointer)
        case ':': *(const void **)result = s ? selectorNamed(s->string, NULL) : NULL; break;
        case '*': *(char **)result = s ? strdup(s->string) : NULL; break;   // kept for the program (never freed)
        case 'f': *(float *)result = n ? (float)n->number : 0; break;
        case 'd': *(double *)result = n ? n->number : 0; break;
        case 'q': case 'Q': *(long long *)result = n ? (long long)n->number : 0; break;
        case '{': {
            char low = lowered(returnType);
            double x = v && v->kind == ARRAY && v->count ? v->items[0].number : 0;
            if (low == 'f') *(float *)result = (float)x; else if (low == 'd') *(double *)result = x;
            else if (low == 'j') *(long long *)result = (long long)x; else *(int32_t *)result = (int32_t)(long long)x;
            break;
        }
        default: *(int32_t *)result = n ? (int32_t)(long long)n->number : 0; break;
    }
}

/// Called by every trampoline with its arguments as 64-bit slots: [sret pointer,] receiver, selector, arguments; or,
/// for a block iOS gave (its invoke), [sret pointer,] the block, arguments.
void operator_objc_dispatch(const uint64_t *slots, int count, void *result, int sretCall) {
    int first = sretCall ? 1 : 0;
    void *sret = sretCall ? (void *)(uintptr_t)(uint32_t)slots[0] : NULL;
    const void *receiver = (const void *)(uintptr_t)(uint32_t)slots[first];
    int block = isIOSBlock(receiver);
    Text request = {0};
    const char *types;
    if (block) {
        types = (const char *)((const IOSBlock *)receiver)->descriptor.rest[0];
        puts_(&request, "{\"op\":\"callblock\",\"recv\":");
        putObject(&request, ((const IOSBlock *)receiver)->handle);
    } else {
        const Selector *selector = (const Selector *)(uintptr_t)(uint32_t)slots[first + 1];
        types = selector->types ? selector->types : "@8@0:4";
        puts_(&request, "{\"op\":\"send\",\"recv\":");
        putObject(&request, receiver);
        puts_(&request, ",\"sel\":");
        putString(&request, selector->name, strlen(selector->name));
    }
    puts_(&request, ",\"args\":[");
    // Past the return type and self (a block's own), and a message's _cmd.
    const char *returnType = skipQualifiers(types);
    const char *p = typeEnd(typeEnd(types));
    if (!block) p = typeEnd(p);
    void **errorOut[16] = {0};
    int index = 0;
    for (int slot = first + (block ? 1 : 2); slot < count && *p; slot++, index++) {
        if (index) puts_(&request, ",");
        putArgument(&request, p, slots[slot], index, errorOut);
        p = typeEnd(p);
    }
    puts_(&request, "]}");
    Value reply = ask(&request);
    Value *outs = member(&reply, "outs");
    for (int i = 0; outs && i < outs->count; i++) {
        int at = atoi(outs->items[i].string);
        if (at >= 0 && at < 16 && errorOut[at]) *errorOut[at] = objectFromValue(outs->items[i].items);
    }
    storeResult(&reply, returnType, result, sret);
}

extern void *const operator_objc_callers[];

/// The index of a selector's types (their WebAssembly signature) among the trampolines and callers.
static int signatureIndex(const char *types) {
    char key[64];
    int n = 0;
    const char *returnType = skipQualifiers(types);
    char ret = returnType[0] == 'v' ? 'v' : lowered(returnType);
    int sret = ret == 'p';
    key[n++] = sret ? 's' : ret;
    key[n++] = ':';
    if (sret) key[n++] = 'i';
    const char *p = typeEnd(types);
    while (*p && n < 60) {
        char low = lowered(p);
        key[n++] = low == 'p' ? 'i' : low;
        p = typeEnd(p);
    }
    key[n] = 0;
    int lo = 0, hi = operator_objc_trampoline_count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = strcmp(operator_objc_trampoline_keys[mid], key);
        if (!c) return mid;
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    char message[160];
    snprintf(message, sizeof message, "a method with this many or these kinds of arguments is not supported (%s)", types);
    fail(message);
    return 0;
}

/// The trampoline for a selector's types (its WebAssembly signature).
static void *trampoline(const char *types) { return operator_objc_trampolines[signatureIndex(types)]; }

/// What a message to `object` calls: the program's method or NSObject's part for its own objects, else a trampoline
/// that sends the message to iOS.
static void *lookupMethod(const void *object, const Selector *selector) {
    ObjCClass *cls = programClassOf(object);
    if (cls) {
        const Method *method = findMethod(cls, selector->name);
        if (method) return method->imp;
        void *imp = builtin(selector->name);
        if (imp) return imp;
        char message[256];
        snprintf(message, sizeof message, "%s %s does not respond to %s", isProgramClass(object) ? "class" : "an object of", cls->name, selector->name);
        fail(message);
    }
    if (isBlock(object) && !isIOSBlock(object)) {
        if (!strcmp(selector->name, "copy")) return (void *)blockCopy;
        if (!strcmp(selector->name, "retain") || !strcmp(selector->name, "autorelease")) return (void *)builtinSelf;
        if (!strcmp(selector->name, "release")) return (void *)builtinNothing;
        fail("a block of the program only answers copy");
    }
    return trampoline(selector->types ? selector->types : "@8@0:4");
}

static Slot lookupSlot;

void *objc_msg_lookup_sender(void **receiver, const Selector *selector, void *sender) {
    (void)sender;
    lookupSlot.method = lookupMethod(receiver ? *receiver : NULL, selector);
    return &lookupSlot;
}

void *objc_msg_lookup(void *receiver, const Selector *selector) { return lookupMethod(receiver, selector); }

/// [super ...] in a method of the program's: the superclass's method, or NSObject's part.
typedef struct { void *receiver; ObjCClass *cls; } Super;
static void *superMethod(Super *super, const Selector *selector) {
    resolveAll();
    const Method *method = super->cls ? findMethod(super->cls, selector->name) : NULL;
    void *imp = method ? method->imp : builtin(selector->name);
    if (!imp) {
        char message[256];
        snprintf(message, sizeof message, "[super %s]: NSObject has no such method here (a class of the program can only subclass NSObject)", selector->name);
        fail(message);
    }
    return imp;
}
void *objc_slot_lookup_super(Super *super, const Selector *selector) { lookupSlot.method = superMethod(super, selector); return &lookupSlot; }
void *objc_msg_lookup_super(Super *super, const Selector *selector) { return superMethod(super, selector); }

void *objc_lookup_class(const char *name, ...) {
    resolveAll();
    Known *known = knownNamed(name);
    if (known) return known->cls;
    Text request = {0};
    puts_(&request, "{\"op\":\"class\",\"name\":");
    putString(&request, name, strlen(name));
    puts_(&request, "}");
    Value reply = ask(&request);
    Value *handle = member(&reply, "h");
    return handle ? handleObject(handle->number) : NULL;
}
void *objc_get_class(const char *name) { return objc_lookup_class(name); }
void *objc_getClass(const char *name) { return objc_lookup_class(name); }

// MARK: Callbacks (iOS calling the program)

/// A value from iOS as an argument of type `type`: its 64-bit slot.
static uint64_t slotFrom(const char *type, Value *v) {
    type = skipQualifiers(type);
    double x = 0;
    char low = lowered(type);
    switch (type[0]) {
        case '@': return (uint32_t)(uintptr_t)(type[1] == '?' ? blockFromValue(v) : objectFromValue(v));
        case '#': return (uint32_t)(uintptr_t)objectFromValue(v);
        case ':': { Value *s = member(v, "s"); return s ? (uint32_t)(uintptr_t)selectorNamed(s->string, NULL) : 0; }
        case '*': { Value *s = member(v, "s"); return s ? (uint32_t)(uintptr_t)strdup(s->string) : 0; }
        case '^':
            // An opaque struct's handle; any other pointer (BOOL *stop) gets a place of its own to write to, which
            // iOS doesn't see.
            if (isOpaquePointer(type) || member(v, "h")) return (uint32_t)(uintptr_t)objectFromValue(v);
            return (uint32_t)(uintptr_t)calloc(1, 64);
        case '{': {
            Value *values = member(v, "v");
            if (low == 'p') {
                char *buffer = calloc(1, structSize(type) + 8);   // kept: the method may keep its address
                storeStruct(type, buffer, values);
                return (uint32_t)(uintptr_t)buffer;
            }
            x = values && values->kind == ARRAY && values->count ? values->items[0].number : 0;
            break;
        }
        default: {
            Value *n = member(v, "n");
            x = n ? n->number : 0;
            if (type[0] == 'B') x = x != 0;
        }
    }
    if (low == 'f') { float f = (float)x; uint32_t b; memcpy(&b, &f, 4); return b; }
    if (low == 'd') { uint64_t b; memcpy(&b, &x, 8); return b; }
    if (low == 'j') return x >= 9223372036854775808.0 ? (uint64_t)x : (uint64_t)(int64_t)x;
    return (uint32_t)(int32_t)(long long)x;
}

/// What a method or block returned (at `result`, as `type`) as the answer's value.
static void putResult(Text *t, const char *type, const char *result) {
    type = skipQualifiers(type);
    switch (type[0]) {
        case 'v': puts_(t, "null"); return;
        case '@': case '#': putObject(t, *(void *const *)result); return;
        case '^': if (isHandle(*(void *const *)result)) putObject(t, *(void *const *)result); else puts_(t, "null"); return;
        case ':': { const Selector *s = *(const Selector *const *)result; if (s) { puts_(t, "{\"s\":"); putString(t, s->name, strlen(s->name)); puts_(t, "}"); } else puts_(t, "null"); return; }
        case '*': { const char *s = *(const char *const *)result; if (s) { puts_(t, "{\"s\":"); putString(t, s, strlen(s)); puts_(t, "}"); } else puts_(t, "null"); return; }
        case '{': {
            char low = lowered(type);
            if (low == 'p') { putStruct(t, type, result); return; }
            puts_(t, "{\"v\":[");
            if (low == 'f') putNumber(t, *(const float *)result);
            else if (low == 'd') putNumber(t, *(const double *)result);
            else if (low == 'j') putNumber(t, (double)*(const long long *)result);
            else putNumber(t, *(const int32_t *)result);
            puts_(t, "]}");
            return;
        }
    }
    puts_(t, "{\"n\":");
    switch (type[0]) {
        case 'f': putNumber(t, *(const float *)result); break;
        case 'd': putNumber(t, *(const double *)result); break;
        case 'q': putInteger(t, *(const long long *)result); break;
        case 'Q': putNumber(t, (double)*(const unsigned long long *)result); break;
        case 'B': putInteger(t, *(const int32_t *)result & 0xff ? 1 : 0); break;
        case 'c': putInteger(t, (signed char)*(const int32_t *)result); break;
        case 'C': putInteger(t, (unsigned char)*(const int32_t *)result); break;
        case 's': putInteger(t, (short)*(const int32_t *)result); break;
        case 'S': putInteger(t, (unsigned short)*(const int32_t *)result); break;
        case 'I': case 'L': putInteger(t, *(const uint32_t *)result); break;
        default: putInteger(t, *(const int32_t *)result); break;
    }
    puts_(t, "}");
}

/// A call from iOS ({"p":ADDRESS,"sel":NAME,"args":[...]}) to a method of the program's object, or to its block (no
/// name): made with the method's own types, its answer {"op":"return","r":VALUE}.
static void answerCallback(Value *call, Text *answer) {
    Value *p = member(call, "p"), *name = member(call, "sel"), *args = member(call, "args");
    void *target = p ? (void *)(uintptr_t)(uint32_t)p->number : NULL;
    const char *types = NULL;
    void *imp = NULL;
    int block = isBlock(target) && !isIOSBlock(target);
    if (block) {
        types = blockSignature(target);
        imp = ((Block *)target)->invoke;
    } else if (name && name->kind == STRING) {
        const Method *method = findMethod(programClassOf(target), name->string);
        if (method) { types = method->types; imp = method->imp; }
    }
    puts_(answer, "{\"op\":\"return\",\"r\":");
    if (!imp || !types) {
        fprintf(stderr, "objc: iOS called %s, which the program's object doesn't have\n", name && name->kind == STRING ? name->string : "a block");
        puts_(answer, "null}");
        return;
    }
    uint64_t slots[16];
    int n = 0, firstArgument;
    slots[n++] = (uint32_t)(uintptr_t)target;
    const char *q = typeEnd(typeEnd(types));   // past the return and self
    if (!block) { slots[n++] = (uint32_t)(uintptr_t)selectorNamed(name->string, types); q = typeEnd(q); }
    firstArgument = n;
    const char *argumentTypes = q;
    for (int i = 0; *q && n < 16; i++, q = typeEnd(q))
        slots[n++] = slotFrom(q, args && args->kind == ARRAY && i < args->count ? &args->items[i] : NULL);
    _Alignas(16) char result[1024] = {0};
    void (*caller)(void *, const uint64_t *, void *) = (void (*)(void *, const uint64_t *, void *))operator_objc_callers[signatureIndex(types)];
    caller(imp, slots, result);
    putResult(answer, types, result);
    // What it wrote through a pointer to a number (BOOL *stop), for iOS to see.
    int outs = 0;
    q = argumentTypes;
    for (int i = firstArgument; i < n && *q; i++, q = typeEnd(q)) {
        const char *type = skipQualifiers(q);
        if (type[0] != '^' || isOpaquePointer(type) || !strchr("cCsSiIlLqQfdB", skipQualifiers(type + 1)[0])) continue;
        puts_(answer, outs++ ? "," : ",\"outs\":{");
        char key[16];
        snprintf(key, sizeof key, "%d", i - firstArgument);
        putString(answer, key, strlen(key));
        puts_(answer, ":");
        const char *pointee = skipQualifiers(type + 1);
        const char *at = (const char *)(uintptr_t)(uint32_t)slots[i];
        int32_t small = 0;
        if (strchr("cCB", pointee[0])) small = pointee[0] == 'c' ? *(const signed char *)at : *(const unsigned char *)at;
        else if (strchr("sS", pointee[0])) small = pointee[0] == 's' ? *(const short *)at : *(const unsigned short *)at;
        else small = *(const int32_t *)at;
        if (strchr("qQfd", pointee[0])) putResult(answer, pointee, at);
        else putResult(answer, "i", (const char *)&small);
    }
    if (outs) puts_(answer, "}");
    puts_(answer, "}");
}

/// Waits up to `seconds` (forever if negative) for iOS to call the program's objects, answering each.
void operator_wait(double seconds) {
    Text request = {0};
    puts_(&request, "{\"op\":\"wait\",\"t\":");
    putNumber(&request, seconds);
    puts_(&request, "}");
    ask(&request);
}

/// Answers iOS's calls until the program is stopped: the end of a program whose work is in its delegates and blocks.
void operator_run(void) { for (;;) operator_wait(-1); }

// MARK: ARC (the app keeps the objects; references here are handles)

void *objc_retain(void *o) { return o; }
void objc_release(void *o) { (void)o; }
void *objc_autorelease(void *o) { return o; }
void *objc_retainAutorelease(void *o) { return o; }
void *objc_autoreleaseReturnValue(void *o) { return o; }
void *objc_retainAutoreleaseReturnValue(void *o) { return o; }
void *objc_retainAutoreleasedReturnValue(void *o) { return o; }
void *objc_unsafeClaimAutoreleasedReturnValue(void *o) { return o; }
void *objc_retainBlock(void *o) { return _Block_copy(o); }   // kept for later: a copy of a block on the stack
void objc_storeStrong(void **location, void *o) { *location = o; }
void *objc_storeWeak(void **location, void *o) { *location = o; return o; }
void *objc_loadWeakRetained(void **location) { return *location; }
void *objc_loadWeak(void **location) { return *location; }
void *objc_initWeak(void **location, void *o) { *location = o; return o; }
void objc_destroyWeak(void **location) { *location = NULL; }
void objc_copyWeak(void **to, void **from) { *to = *from; }
void objc_moveWeak(void **to, void **from) { *to = *from; *from = NULL; }
void *objc_autoreleasePoolPush(void) { return NULL; }
void objc_autoreleasePoolPop(void *pool) { (void)pool; }

// MARK: C functions (stubs made by `objc cstubs`)

/// A C kind's size in the program (wasm32): long is 4 bytes here, 8 in iOS.
static size_t kindSize(const char *kind, size_t length) {
    if (!strncmp(kind, "i8", length) || !strncmp(kind, "u8", length)) return 1;
    if (!strncmp(kind, "i16", length) || !strncmp(kind, "u16", length)) return 2;
    if (!strncmp(kind, "i64", length) || !strncmp(kind, "u64", length) || !strncmp(kind, "f64", length)) return 8;
    return 4;
}

/// The members of "s:K,K,..." read from `base` (laid out for wasm32) as an array of numbers.
static void putKindsStruct(Text *t, const char *kinds, const char *base) {
    size_t offset = 0;
    int first = 1;
    puts_(t, "{\"v\":[");
    while (*kinds) {
        const char *end = strchr(kinds, ',');
        size_t length = end ? (size_t)(end - kinds) : strlen(kinds);
        size_t size = kindSize(kinds, length);
        offset = (offset + size - 1) / size * size;
        const char *at = base + offset;
        double v;
        if (!strncmp(kinds, "f32", length)) v = *(const float *)at;
        else if (!strncmp(kinds, "f64", length)) v = *(const double *)at;
        else if (size == 8) v = kinds[0] == 'u' ? (double)*(const unsigned long long *)at : (double)*(const long long *)at;
        else if (size == 4) v = kinds[0] == 'u' ? (double)*(const unsigned *)at : (double)*(const int *)at;
        else if (size == 2) v = kinds[0] == 'u' ? (double)*(const unsigned short *)at : (double)*(const short *)at;
        else v = kinds[0] == 'u' ? (double)*(const unsigned char *)at : (double)*(const signed char *)at;
        if (!first) puts_(t, ",");
        first = 0;
        putNumber(t, v);
        offset += size;
        kinds += length;
        if (*kinds == ',') kinds++;
    }
    puts_(t, "]}");
}

static void storeKindsStruct(const char *kinds, char *base, Value *values) {
    size_t offset = 0;
    int index = 0;
    while (*kinds) {
        const char *end = strchr(kinds, ',');
        size_t length = end ? (size_t)(end - kinds) : strlen(kinds);
        size_t size = kindSize(kinds, length);
        offset = (offset + size - 1) / size * size;
        double v = values && values->kind == ARRAY && index < values->count ? values->items[index].number : 0;
        char *at = base + offset;
        if (!strncmp(kinds, "f32", length)) *(float *)at = (float)v;
        else if (!strncmp(kinds, "f64", length)) *(double *)at = v;
        else if (size == 8) *(long long *)at = (long long)v;
        else if (size == 4) *(int *)at = (int)(long long)v;
        else if (size == 2) *(short *)at = (short)v;
        else *(char *)at = (char)v;
        offset += size;
        index++;
        kinds += length;
        if (*kinds == ',') kinds++;
    }
}

// A pointer into the program's memory ("buf:ELEM:COUNT:DIR"): the app has memory of its own, so what is there goes
// with the request (COUNT elements of kind ELEM, obj for pointers, which travel as handles), and with DIR "io" comes
// back after the call. COUNT is pN (the value of parameter N), rN (the length of the CFRange parameter N), a number,
// or u (unknown, for what is only read: up to 64 elements, as far as the program's memory goes).
typedef struct { char elem[8]; char count[16]; int out; } Buffer;

static Buffer bufferOf(const char *kind, size_t length) {
    Buffer b = {{0}, {0}, 0};
    const char *end = kind + length, *p = kind;
    const char *colon = memchr(p, ':', (size_t)(end - p));
    if (!colon) return b;
    size_t n = (size_t)(colon - p) < sizeof b.elem - 1 ? (size_t)(colon - p) : sizeof b.elem - 1;
    memcpy(b.elem, p, n);
    p = colon + 1;
    colon = memchr(p, ':', (size_t)(end - p));
    if (!colon) return b;
    n = (size_t)(colon - p) < sizeof b.count - 1 ? (size_t)(colon - p) : sizeof b.count - 1;
    memcpy(b.count, p, n);
    b.out = memchr(colon, 'o', (size_t)(end - colon)) != NULL;
    return b;
}

static long long bufferCount(const Buffer *b, const uint64_t *slots, int count) {
    long long n = 1;
    if (b->count[0] == 'p') { int i = atoi(b->count + 1); n = i < count ? (long long)(int64_t)slots[i] : 0; }
    else if (b->count[0] == 'r') {
        int i = atoi(b->count + 1);
        const char *range = i < count ? (const char *)(uintptr_t)(uint32_t)slots[i] : NULL;
        n = range ? *(const int32_t *)(range + 4) : 0;   // CFRange's length, after its location (two 32-bit longs)
    } else if (b->count[0] == 'u') return -1;
    else n = atoll(b->count);
    if (n < 0) n = 0;
    if (n > (1 << 22)) n = 1 << 22;
    return n;
}

static int isPointerKind(const char *elem) { return !strcmp(elem, "obj") || !strcmp(elem, "ptr"); }

static void putBuffer(Text *t, const Buffer *b, const char *base, long long n) {
    if (!base) { puts_(t, "null"); return; }
    size_t size = isPointerKind(b->elem) ? 4 : kindSize(b->elem, strlen(b->elem));
    if (n < 0) {
        size_t end = __builtin_wasm_memory_size(0) * 65536, at = (size_t)(uintptr_t)base;
        n = at < end ? (long long)((end - at) / size) : 0;
        if (n > 64) n = 64;
    }
    puts_(t, "{\"b\":[");
    for (long long i = 0; i < n; i++) {
        const char *at = base + i * size;
        if (i) puts_(t, ",");
        if (isPointerKind(b->elem)) {
            const void *o = *(void *const *)at;
            if (o && isHandle(o)) putInteger(t, (long long)((uintptr_t)o >> 1)); else puts_(t, "0");
        } else if (!strcmp(b->elem, "f32")) putNumber(t, *(const float *)at);
        else if (!strcmp(b->elem, "f64")) putNumber(t, *(const double *)at);
        else if (size == 8) putInteger(t, *(const long long *)at);
        else if (size == 4) putInteger(t, b->elem[0] == 'u' ? (long long)*(const uint32_t *)at : (long long)*(const int32_t *)at);
        else if (size == 2) putInteger(t, b->elem[0] == 'u' ? (long long)*(const uint16_t *)at : (long long)*(const int16_t *)at);
        else putInteger(t, b->elem[0] == 'u' ? (long long)*(const uint8_t *)at : (long long)*(const int8_t *)at);
    }
    puts_(t, "]}");
}

static void storeBuffer(const Buffer *b, char *base, long long n, Value *values) {
    if (!base || n < 0 || !values || values->kind != ARRAY) return;
    size_t size = isPointerKind(b->elem) ? 4 : kindSize(b->elem, strlen(b->elem));
    for (long long i = 0; i < n && i < values->count; i++) {
        char *at = base + i * size;
        double v = values->items[i].number;
        if (isPointerKind(b->elem)) *(void **)at = handleObject(v);
        else if (!strcmp(b->elem, "f32")) *(float *)at = (float)v;
        else if (!strcmp(b->elem, "f64")) *(double *)at = v;
        else if (size == 8) *(long long *)at = (long long)v;
        else if (size == 4) *(int32_t *)at = (int32_t)(long long)v;
        else if (size == 2) *(int16_t *)at = (int16_t)(long long)v;
        else *(int8_t *)at = (int8_t)(long long)v;
    }
}

/// Called by each stub: the function's name, its kinds ("ret;param;..."), the arguments as 64-bit slots (a struct
/// by its address in the program) and where the result goes.
void operator_cbridge_call(const char *function, const char *signature, const uint64_t *slots, int count, void *result) {
    Text request = {0};
    puts_(&request, "{\"op\":\"call\",\"fn\":");
    putString(&request, function, strlen(function));
    puts_(&request, ",\"sig\":");
    putString(&request, signature, strlen(signature));
    puts_(&request, ",\"args\":[");
    const char *p = strchr(signature, ';');
    char returned[512];
    size_t returnLength = p ? (size_t)(p - signature) : strlen(signature);
    if (returnLength >= sizeof returned) returnLength = sizeof returned - 1;
    memcpy(returned, signature, returnLength);
    returned[returnLength] = 0;
    for (int i = 0; i < count && p; i++) {
        const char *kind = p + 1;
        p = strchr(kind, ';');
        size_t length = p ? (size_t)(p - kind) : strlen(kind);
        uint64_t raw = slots[i];
        if (i) puts_(&request, ",");
        if (!strncmp(kind, "buf:", 4)) {
            Buffer b = bufferOf(kind + 4, length - 4);
            putBuffer(&request, &b, (const char *)(uintptr_t)(uint32_t)raw, bufferCount(&b, slots, count));
        } else if (!strncmp(kind, "s:", 2)) {
            char kinds[512];
            size_t n = length - 2 < sizeof kinds - 1 ? length - 2 : sizeof kinds - 1;
            memcpy(kinds, kind + 2, n);
            kinds[n] = 0;
            putKindsStruct(&request, kinds, (const char *)(uintptr_t)(uint32_t)raw);
        } else if (!strncmp(kind, "str", length)) {
            const char *s = (const char *)(uintptr_t)(uint32_t)raw;
            if (s) { puts_(&request, "{\"s\":"); putString(&request, s, strlen(s)); puts_(&request, "}"); }
            else puts_(&request, "null");
        } else if (!strncmp(kind, "obj", length) || !strncmp(kind, "ptr", length)) {
            putObject(&request, (const void *)(uintptr_t)(uint32_t)raw);
        } else if (!strncmp(kind, "f32", length)) {
            float f; uint32_t b = (uint32_t)raw; memcpy(&f, &b, 4);
            puts_(&request, "{\"n\":"); putNumber(&request, f); puts_(&request, "}");
        } else if (!strncmp(kind, "f64", length)) {
            double d; memcpy(&d, &raw, 8);
            puts_(&request, "{\"n\":"); putNumber(&request, d); puts_(&request, "}");
        } else if (kind[0] == 'u') {
            puts_(&request, "{\"n\":"); putNumber(&request, (double)raw); puts_(&request, "}");
        } else {
            puts_(&request, "{\"n\":"); putInteger(&request, (long long)(int64_t)raw); puts_(&request, "}");
        }
    }
    puts_(&request, "]}");
    Value reply = ask(&request);
    // What iOS wrote into the program's buffers.
    Value *outs = member(&reply, "o");
    for (int i = 0; outs && i < count; i++) {
        const char *kind = signature;
        for (int k = 0; k <= i && kind; k++) { kind = strchr(kind, ';'); if (kind) kind++; }
        if (!kind || strncmp(kind, "buf:", 4)) continue;
        const char *end = strchr(kind, ';');
        Buffer b = bufferOf(kind + 4, end ? (size_t)(end - kind - 4) : strlen(kind + 4));
        if (!b.out) continue;
        char key[16];
        snprintf(key, sizeof key, "%d", i);
        storeBuffer(&b, (char *)(uintptr_t)(uint32_t)slots[i], bufferCount(&b, slots, count), member(outs, key));
    }
    if (!result || !strcmp(returned, "v")) return;
    Value *r = member(&reply, "r");
    Value *h = r ? member(r, "h") : NULL, *n = r ? member(r, "n") : NULL, *s = r ? member(r, "s") : NULL, *v = r ? member(r, "v") : NULL;
    if (!strncmp(returned, "s:", 2)) { storeKindsStruct(returned + 2, result, v); return; }
    if (!strcmp(returned, "obj") || !strcmp(returned, "ptr")) { *(void **)result = h ? handleObject(h->number) : NULL; return; }
    if (!strcmp(returned, "str")) { *(char **)result = s ? strdup(s->string) : NULL; return; }
    double x = n ? n->number : 0;
    if (!strcmp(returned, "f32")) *(float *)result = (float)x;
    else if (!strcmp(returned, "f64")) *(double *)result = x;
    else {
        size_t size = kindSize(returned, strlen(returned));
        if (size == 8) *(long long *)result = (long long)x;
        else if (size == 4) *(int *)result = (int)(long long)x;
        else if (size == 2) *(short *)result = (short)x;
        else *(char *)result = (char)x;
    }
}

/// A constant iOS defines (kCFAllocatorDefault, kCFTypeArrayCallBacks' address...): read through the app, as `kind`.
void operator_cbridge_global(const char *name, const char *kind, void *result) {
    Text request = {0};
    puts_(&request, "{\"op\":\"global\",\"name\":");
    putString(&request, name, strlen(name));
    puts_(&request, ",\"kind\":");
    putString(&request, kind, strlen(kind));
    puts_(&request, "}");
    Value reply = ask(&request);
    Value *r = member(&reply, "r");
    Value *h = r ? member(r, "h") : NULL, *n = r ? member(r, "n") : NULL, *s = r ? member(r, "s") : NULL;
    if (!strcmp(kind, "obj") || !strcmp(kind, "ptr") || !strcmp(kind, "addr")) { *(void **)result = h ? handleObject(h->number) : NULL; return; }
    if (!strcmp(kind, "str")) { *(char **)result = s ? strdup(s->string) : NULL; return; }
    double x = n ? n->number : 0;
    if (!strcmp(kind, "f32")) *(float *)result = (float)x;
    else if (!strcmp(kind, "f64")) *(double *)result = x;
    else {
        size_t size = kindSize(kind, strlen(kind));
        if (size == 8) *(long long *)result = (long long)x;
        else if (size == 4) *(int *)result = (int)(long long)x;
        else if (size == 2) *(short *)result = (short)x;
        else *(char *)result = (char)x;
    }
}
