import MainModuleFactory, {MainModule} from "../build/bjvm_main";

type BovineOSOptions = {
    // Location of JDK runtime artifacts
    runtimeUrl: string;
    // Download progress
    progress?: (loaded: number, total: number) => void;
    // Additional files to load from the runtime directory (e.g. jars)
    additionalRuntimeFiles: string[];
    // Location of the wasm binary (use default loading logic if not provided)
    wasmLocation?: string;
    // default is console.log. If null is passed, output is suppressed.
    stdout?: (bytes: Uint8Array) => void | null;
    // default is console.error. If null is passed, output is suppressed.
    stderr?: (bytes: Uint8Array) => void | null;
    // Fetch parameters
    fetchParams?: RequestInit;
};

export const DEFAULT_HEAP_SIZE = 1 << 26;  // 64 MB

type VMOptions = {
    // Fixed at instantiation time and not growable
    heapSize?: number;
    // Colon-separated class path (just like normal Java)
    classpath: string;
    // Allow compiled frames on all threads of this VM (default true in JIT builds).
    jit?: boolean;
    // Restrict compilation to numeric loops. Fixed at VM creation.
    jitLoopsOnly?: boolean;
    // Initial value of the preëmption frequency; can be changed later
    preemptionFrequencyUs?: number;
    // Additional natives to be callable from Java code, using javah naming conventions. See
    // https://docs.oracle.com/javase/1.5.0/docs/guide/jni/spec/design.html. An example is a function Math.clz32,
    // which would be named Java_java_lang_Math_clz32. The function signature is (JNIEnv*, jclass, jint)jint.
    natives?: Record<string, Function>;
};

export class BovineOS {
    _module: MainModule;

    public options: BovineOSOptions;
    public FS: MainModule["FS"];

    constructor (options: BovineOSOptions, module: MainModule) {
        this.options = options;
        this._module = module;
        this.FS = module.FS;
    }

    /**
     * Create a virtual machine.
     * @param options The options for the VM.
     * @typeParam Classes The set of classes on the classpath.
     */
    makeVM<Classes>(options: VMOptions): BovineVM<Classes> {
        return new BovineVM(this, options);
    }
}


// A promise type for which we can also attempt to call the function synchronously.
type ForceablePromise<T> = Promise<T> & {
    // - The promise resolves normally if __forceSync is not called.
    // - If __forceSync is called after the promise has resolved, it throws a JS error.
    // - Successful synchronous execution consumes the result and releases its native record.
    // - If __forceSync fails, it will return { success: false, illegalStateException: e } where e is an error containing
    //   a backtrace to the function which forced a yielding to occur. thread->current_exception is NOT set. The promise
    //   will resolve normally.
    // - If __forceSync succeeds, it returns { success: true, value } or throws the Java exception.
    //
    // This function is intended for internal use by sync().
    __forceSync(raiseIllegalState: boolean): { success: true, value: T } | { success: false, illegalStateException: BaseHandle | null};
};

export function sync<T>(toExecute: ForceablePromise<T>): T {
    const result = toExecute.__forceSync(true);
    if (result.success) {
        return result.value;
    } else if (result.success === false /* convince TS */) {
        throw result.illegalStateException;
    } else {
        throw 'unreachable';
    }
}

class BovineThread<Classes> {
    readonly ptr: number;
    vm: BovineVM<Classes>;
    private tail?: Promise<boolean>;

    constructor(vm: BovineVM<Classes>, ptr: number) {
        this.vm = vm;
        this.ptr = ptr;
    }

    async _runConstructor(method: MethodInfo, ...args: any[]): Promise<any> {
        const this_ = this.vm._module._ffi_allocate_object(this.ptr, method.methodPointer);
        if (!this_) {
            this.throwThreadException();
        }
        const handle = this.vm.createHandle(this_);
        await this._runMethod(method, handle, ...args);
        return handle;
    }

    // Create a raw (unmanaged) pointer to a java/lang/String
    createString(str: string): number {
        const module = this.vm._module;
        // The JVM accepts modified UTF-8. Encode each UTF-16 code unit, including
        // surrogate pairs and NUL, in at most three bytes.
        const malloced = module._malloc(3 * str.length + 1);
        maybeOutOfMemory(malloced);
        const bytes = module.HEAPU8;
        let end = malloced;
        for (let i = 0; i < str.length; i++) {
            const c = str.charCodeAt(i);
            if (c > 0 && c < 0x80) {
                bytes[end++] = c;
            } else {
                if (c < 0x800) {
                    bytes[end++] = 0xc0 | (c >> 6);
                } else {
                    bytes[end++] = 0xe0 | (c >> 12);
                    bytes[end++] = 0x80 | ((c >> 6) & 63);
                }
                bytes[end++] = 0x80 | (c & 63);
            }
        }
        const ptr = module._ffi_create_string(this.ptr, malloced, end - malloced);
        module._free(malloced);
        this.throwThreadException();
        return ptr;
    }

    _runMethod(method: MethodInfo, ...args: any[]): ForceablePromise<any> {
        const module = this.vm._module;
        const argsPtr = module._malloc(args.length * 8);
        if (args.length) maybeOutOfMemory(argsPtr);
        let executionRecord = 0;

        let freed = false;
        const freeData = () => {
            if (freed) return;
            freed = true;
            // Shutdown owns every record still registered with the scheduler.
            if (executionRecord && !this.vm.disposed)
                module._ffi_free_execution_record(executionRecord);
        };

        const strings: BaseHandle[] = [];
        try {
            const parsed = parseMethodDescriptor(method);
            const isInstanceMethod = !(method.accessFlags & 0x0008);
            for (let i = +isInstanceMethod; i < args.length; ++i) {
                if (typeof args[i] === "string" && parsed.parameterTypes[i - +isInstanceMethod]!.kind === "L") {
                    const handle = this.vm.createHandle(this.createString(args[i]), true) as BaseHandle;
                    args[i] = handle;
                    strings.push(handle);
                }
            }
            let j = 0;
            if (isInstanceMethod) {
                setJavaType(this, argsPtr, { kind: 'L', className: "" }, args[0]);
                j++;
            }
            const nonInstanceArgc = args.length - +isInstanceMethod;
            for (let i = 0; i < nonInstanceArgc; i++, j++) {
                setJavaType(this, argsPtr + j * 8, parsed.parameterTypes[i]!, args[j]!);
            }
            const scheduled = this.vm.scheduleMethod(this, method, argsPtr);
            executionRecord = scheduled.record;
            this.tail = scheduled.waitForResolution;
            const readResult = () => {
                if (parsed.returnType.kind !== 'V') {
                    const resultPtr = module._ffi_get_execution_record_result_pointer(executionRecord);
                    return readJavaType(this.vm, resultPtr, parsed.returnType);
                }
            }

            const promise = (async () => {
                try {
                    const completed = await scheduled.waitForResolution;
                    if (freed) return; // consumed synchronously
                    // A ready record may have been destroyed between its
                    // notification and this promise continuation.
                    this.vm.assertLive();
                    if (!completed) return;
                    this.throwThreadException();
                    return readResult();
                } finally {
                    freeData();
                }
            })() as ForceablePromise<any>;

            promise.__forceSync = (_raiseIllegalState: boolean) => {
                this.vm.assertLive();
                if (freed || module._ffi_rr_record_is_ready(scheduled.record)) {
                    throw new Error("The Java call has already completed");
                }
                const status = module._ffi_execute_immediately(scheduled.record);
                if (this.vm.disposed) {
                    freeData();
                    this.vm.assertLive();
                }
                if (status === 0) {
                    scheduled.cancelResolution();
                    try {
                        this.throwThreadException();
                        return { success: true, value: readResult() };
                    } finally {
                        freeData();
                    }
                }
                const ptr = module._ffi_get_current_exception(this.ptr);
                const handle = this.vm.createHandle(ptr) as BaseHandle | null;
                module._ffi_clear_current_exception(this.ptr);
                return { success: false, illegalStateException: handle };
            };

            return promise;
        } catch (e: any) {
            freeData();
            throw e;
        } finally {
            // rr_scheduler_run copies the arguments before returning.
            module._free(argsPtr);
            for (const handle of strings) handle.drop();
        }
    }

    throwThreadException() {
        const module = this.vm._module;
        let ptr = module._ffi_get_current_exception(this.ptr);
        if (!ptr) {
            return;
        }
        const handle = this.vm.createHandle(ptr);
        module._ffi_clear_current_exception(this.ptr);
        throw handle;
    }

    getArrayLength(array: BaseHandle): number {
        const module = this.vm._module;
        return module._ffi_get_array_length(ptr(array));
    }

    readArray(array: BaseHandle, index: number): any {
        const module = this.vm._module;
        let elementPtr = module._ffi_get_element_ptr(this.ptr, ptr(array), index);
        this.throwThreadException();

        let javaType: JavaType;
        let classify: Classification = module._ffi_classify_array(ptr(array));
        enum Classification {
            BYTE_ARRAY = 0,
            SHORT_ARRAY = 1,
            INT_ARRAY = 2,
            LONG_ARRAY = 3,
            FLOAT_ARRAY = 4,
            DOUBLE_ARRAY = 5,
            CHAR_ARRAY = 6,
            BOOLEAN_ARRAY = 7,
            OBJECT_ARRAY = 8
        }

        switch (classify) {
            case Classification.BYTE_ARRAY:
                javaType = { kind: 'B', className: "" };
                break;
            case Classification.SHORT_ARRAY:
                javaType = { kind: 'S', className: "" };
                break;
            case Classification.INT_ARRAY:
                javaType = { kind: 'I', className: "" };
                break;
            case Classification.LONG_ARRAY:
                javaType = { kind: 'J', className: "" };
                break;
            case Classification.FLOAT_ARRAY:
                javaType = { kind: 'F', className: "" };
                break;
            case Classification.DOUBLE_ARRAY:
                javaType = { kind: 'D', className: "" };
                break;
            case Classification.CHAR_ARRAY:
                javaType = { kind: 'C', className: "" };
                break;
            case Classification.BOOLEAN_ARRAY:
                javaType = { kind: 'Z', className: "" };
                break;
            case Classification.OBJECT_ARRAY:
                javaType = { kind: 'L', className: "" };
                break;
            default:
                throw new Error("Internal error: Bad array classification");
        }

        return readJavaType(this.vm, elementPtr, javaType);
    }

    // Join the thread, blocking until it completes all currently scheduled methods.
    async join(): Promise<void> {
        await this.tail;
        this.vm.assertLive();
    }
}

type ValidClassName<Classes> = string & keyof Classes;
type LoadClass<C> = any & { new(): C };

function forwardBytes(call: (text: string) => void): (text: Uint8Array) => void {
    return (text: Uint8Array) => {
        let buffer = "";
        for (let i = 0; i < text.length; ++i) {
            buffer += String.fromCharCode(text[i]!);
        }
        call(buffer);
    }
}

function maybeOutOfMemory(malloced: number) {
    if (malloced === 0) {
        throw new Error("Out of memory!");
    }
}

type JavaType = {
    kind: 'L' | 'I' | 'F' | 'D' | 'J' | 'S' | 'B' | 'C' | 'Z' | 'V';
    className: string;
};


function readJavaType(vm: BovineVM<any>, addr: number, type: JavaType): any {
    const module = vm._module;
    switch (type.kind) {
        case "L":
            return vm.createHandle(module.getValue(addr, "i32"));
        case "I":
            return module.getValue(addr, "i32");
        case "F":
            return module.getValue(addr, "float");
        case "D":
            return module.getValue(addr, "double");
        case "J":
            return module.getValue(addr, "i64");
        case "S":
            return module.getValue(addr, "i16");
        case "B":
            return module.getValue(addr, "i8");
        case "C":
            return String.fromCharCode(module.getValue(addr, "i16"));
        case "Z":
            return module.getValue(addr, "i8") !== 0;
        default:
            throw new Error("Invalid java type: " + type)
    }
}

function explainObject(value: any) {
    if (value === null) {
        return "null";
    }
    if (typeof value === "object") {
        return value.constructor.name;
    }
    return typeof value;
}

function setJavaType(thread: BovineThread<any>, addr: number, type: JavaType, value: any) {
    const module = thread.vm._module;
    switch (type.kind) {
        case "L":
            if (value === null) {
                module.setValue(addr, 0, "i32");
                return;
            }
            if (typeof value === "string") {
                const strPtr = thread.createString(value);
                module.setValue(addr, strPtr, "i32");
                return;
            }
            if (!(value instanceof BaseHandle)) {
                throw new TypeError("Expected BaseHandle, not " + explainObject(value));
            }
            if (value.vm !== thread.vm) throw new TypeError("Handle belongs to a different VM");
            module.setValue(addr, ptr(value), "i32");
            return;
        case "I":
            module.setValue(addr, value, "i32");
            return;
        case "F":
            module.setValue(addr, value, "float");
            return;
        case "D":
            module.setValue(addr, value, "double");
            return;
        case "J":
            module.setValue(addr, value, "i64");
            return;
        case "S":
            module.setValue(addr, value, "i16");
            return;
        case "B":
            module.setValue(addr, value, "i8");
            return;
        case "C":
            module.setValue(addr, value.charCodeAt(0), "i16");
            return;
        case "Z":
            module.setValue(addr, value ? 1 : 0, "i8");
            return;
        default:
            throw new Error("Invalid java type: " + type)
    }
}

type FieldInfo = {
    name: string;
    type: JavaType;
    accessFlags: number;
    byteOffset: number;
};

type ParsedMethodDescriptor = {
    returnType: JavaType;
    parameterTypes: JavaType[];
};

function makePrimitiveArrayName(descElement: string, dims: number) {
    return "[".repeat(dims) + descElement;
}

function makeArrayName(s: string, dims: number): string {
    return "[".repeat(dims) + "L" + s;
}

function parseParameterType(desc: string, i: number, parameterTypes: JavaType[]) {
    let dims = 0;
    while (desc[i] === '[') {
        ++i;
        ++dims;
    }
    if (desc[i] == 'L') {
        let j = i + 1;
        while (desc[i] !== ';') {
            i++;
        }
        parameterTypes.push({ kind: 'L', className: makeArrayName(desc.substring(j, i), dims) } as JavaType);
    } else {
        parameterTypes.push(dims ?
            { kind: 'L', className: makePrimitiveArrayName(desc[i]!, dims) } :
            { kind: desc[i]!, className: "" } as JavaType);
    }
    i++;
    return i;
}

function parseMethodDescriptor(method: MethodInfo): ParsedMethodDescriptor {
    if (method.parsedDescriptor)
        return method.parsedDescriptor
    const desc = method.descriptor;
    let i = 1;
    let parameterTypes: JavaType[] = [];
    while (desc[i] !== ')') {
        i = parseParameterType(desc, i, parameterTypes);
    }
    const returnType: JavaType[] = [];
    if (desc[i + 1] === 'V') {
        returnType.push({ kind: 'V', className: "" });
    } else {
        parseParameterType(desc, i + 1, returnType);
    }
    return method.parsedDescriptor = { returnType: returnType[0]!, parameterTypes };
}

type MethodInfo = {
    name: string;
    descriptor: string;
    methodPointer: number;
    accessFlags: number;
    parameterNames: string[];
    index: number;
    parsedDescriptor?: ParsedMethodDescriptor;
};

type ClassInfo = {
    binaryName: string,
    fields: FieldInfo[],
    methods: MethodInfo[],
};

function ptr(handle: BaseHandle) {
    if (handle.handleIndex === -1) {
        throw new Error("Attempting to de-reference dropped handle");
    }
    return handle.vm._module._deref_js_handle(handle.vm.ptr, handle.handleIndex);
}

// Handle to a Java object
class BaseHandle {
    // @ts-ignore
    vm: BovineVM<any>;  // constructed manually, and we don't want a constructor for the class
    // @ts-ignore
    handleIndex: number;

    drop() {
        if (this.handleIndex === -1) {  // already dropped
            return;
        }
        if (!this.vm.disposed) {
            this.vm.handleRegistry.unregister(this.vm.unregistrationTokens[this.handleIndex]!);
            this.vm._module._drop_js_handle(this.vm.ptr, this.handleIndex);
        }
        this.handleIndex = -1;
    }
}

function stringifyParameter(type: JavaType) {
    switch (type.kind) {
        case 'L':
            return type.className.replaceAll('/', "_");
        default:
            return type.kind;
    }
}

// Lower costs are preferred. A safe integer is usually an int, a fractional
// number a double, a bigint a long and a JS string a java.lang.String.
function conversionCost(vm: BovineVM<any>, value: unknown, type: JavaType): number {
    const integer = typeof value === 'number' && Number.isSafeInteger(value);
    switch (type.kind) {
        case 'Z': return typeof value === 'boolean' ? 0 : Infinity;
        case 'C': return typeof value === 'string' && value.length === 1 ? 1 : Infinity;
        case 'I': return integer && value === (value | 0) ? 0 : Infinity;
        case 'S': return integer && value >= -32768 && value <= 32767 ? 1 : Infinity;
        case 'B': return integer && value >= -128 && value <= 127 ? 2 : Infinity;
        case 'J': return typeof value === 'bigint' ? 0 : integer ? 3 : Infinity;
        case 'D': return typeof value === 'number' ? (integer ? 4 : 0) : Infinity;
        case 'F': return typeof value === 'number' ? (integer ? 5 : 1) : Infinity;
        case 'L': {
            const name = type.className;
            if (value === null) return name === 'Ljava/lang/Object' ? 2 : 1;
            if (typeof value === 'string') {
                if (name === 'Ljava/lang/String') return 0;
                if (name === 'Ljava/lang/Object') return 3;
                return ['Ljava/lang/CharSequence', 'Ljava/io/Serializable', 'Ljava/lang/Comparable',
                    'Ljava/lang/constant/Constable', 'Ljava/lang/constant/ConstantDesc'].includes(name) ? 2 : Infinity;
            }
            if (!(value instanceof BaseHandle) || value.vm !== vm) return Infinity;
            if (name === 'Ljava/lang/Object') return 2;
            const target = name.startsWith('L') ? name.slice(1) : name + (name.includes('L') ? ';' : '');
            if (value.constructor.name === target) return 0;
            return vm.isInstance(value, target) ? 1 : Infinity;
        }
        default: return Infinity;
    }
}

function resolveOverload(vm: BovineVM<any>, name: string, methods: MethodInfo[], args: unknown[]): MethodInfo {
    // Keep existing coercions for non-overloaded calls and explicit suffixes.
    if (methods.length === 1) return methods[0]!;
    const matches = methods.map(method => ({
        method,
        costs: parseMethodDescriptor(method).parameterTypes.map((type, i) => conversionCost(vm, args[i], type))
    })).filter(m => m.costs.every(Number.isFinite));
    // Do not guess for unrelated reference types, or when each candidate
    // needs a better conversion for a different argument.
    const best = matches.filter(m => !matches.some(other =>
        other.costs.every((cost, i) => cost <= m.costs[i]!) &&
        other.costs.some((cost, i) => cost < m.costs[i]!)));
    if (best.length === 1) return best[0]!.method;
    const names = methods.map(m => explicitName(name, m));
    throw new TypeError(`${best.length ? "Ambiguous" : "No matching"} overload for ${name}. Use ${names.join(" or ")}`);
}

function explicitName(name: string, method: MethodInfo) {
    return `${name}_$${parseMethodDescriptor(method).parameterTypes.map(stringifyParameter).join('$')}`;
}

function installMethods(vm: BovineVM<any>, target: object, methods: MethodInfo[]) {
    const groups = new Map<string, Map<number, MethodInfo[]>>();
    function add(name: string, method: MethodInfo) {
        const argc = parseMethodDescriptor(method).parameterTypes.length;
        if (!groups.has(name)) groups.set(name, new Map());
        const group = groups.get(name)!;
        if (!group.has(argc)) group.set(argc, []);
        const candidates = group.get(argc)!;
        // A compiler-generated bridge can share the original parameter
        // descriptor while changing the return type.
        const params = method.descriptor.split(')')[0];
        const same = candidates.findIndex(m => m.descriptor.split(')')[0] === params);
        if (same < 0) candidates.push(method);
        else if (candidates[same]!.accessFlags & 0x0040) candidates[same] = method;
    }
    for (const method of methods) {
        const name = method.name === 'drop' && !(method.accessFlags & 0x0008) ? 'drop$' : method.name;
        add(name, method);
    }
    for (const [name, group] of [...groups]) {
        for (const candidates of group.values()) {
            if (candidates.length > 1) {
                for (const method of candidates) add(explicitName(name, method), method);
            }
        }
    }
    for (const [name, group] of groups) {
        Object.defineProperty(target, name, {
            configurable: true, writable: true,
            value(this: BaseHandle, ...args: unknown[]) {
                vm.assertLive();
                const candidates = group.get(args.length);
                if (!candidates) {
                    throw new RangeError(`Invalid number of arguments (expected one of ${[...group.keys()].join(', ')}, got ${args.length})`);
                }
                const method = resolveOverload(vm, name, candidates, args);
                const thread = vm.getActiveThread();
                if (method.name === '<init>') return thread._runConstructor(method, ...args);
                return method.accessFlags & 0x0008
                    ? thread._runMethod(method, ...args)
                    : thread._runMethod(method, this, ...args);
            }
        });
    }
}

function createClassImpl<Classes>(vm: BovineVM<Classes>, bjvm_classdesc_ptr: number) {
    const module = vm._module;
    const classInfoStr = module._ffi_get_class_json(bjvm_classdesc_ptr);
    const info = module.UTF8ToString(classInfoStr);
    module._free(classInfoStr);
    const classInfo: ClassInfo = JSON.parse(info);
    const Class = class extends BaseHandle {};
    Object.defineProperty(Class, 'name', { value: classInfo.binaryName });
    const methods = classInfo.methods.filter(m => m.accessFlags & 0x0001);
    const staticLike = (m: MethodInfo) => !!(m.accessFlags & 0x0008) || m.name === '<init>';
    installMethods(vm, Class, methods.filter(staticLike));
    installMethods(vm, Class.prototype, methods.filter(m => !staticLike(m)));
    if (classInfo.binaryName.startsWith('[')) {
        Object.defineProperties(Class.prototype, {
            get: { value(this: BaseHandle, index: number) { return vm.getActiveThread().readArray(this, index); } },
            length: { get(this: BaseHandle) { return vm.getActiveThread().getArrayLength(this); } }
        });
    }
    return Class;
}

export class BovineVM<Classes> {
    private readonly jitLoopsOnly: boolean;
    private closed = false;
    private outputDepth = 0;
    private callbacks: number[] = [];

    get disposed() { return this.closed; }

    assertLive() {
        if (this.closed) throw new Error("The VM has been disposed");
    }

    // Threads, handles and generated classes may outlive their VM. Gate
    // access centrally before they can use stale pointers in a reused heap.
    get _module(): MainModule {
        this.assertLive();
        return this.os._module;
    }

    options: VMOptions;
    unregistrationTokens: Array<{}> = [];

    readonly ptr: number = 0;
    private os: BovineOS;
    private activeThread: BovineThread<Classes>;
    private primordialThread: BovineThread<Classes>;

    private stdout: (bytes: Uint8Array) => void | null;
    private stderr: (bytes: Uint8Array) => void | null;

    handleRegistry: FinalizationRegistry<number> = new FinalizationRegistry((index: number) => {
        if (!this.closed) this._module._drop_js_handle(this.ptr, index);
    });
    private namedClasses: Map<number /* bjvm_classdesc* */, any> = new Map();

    constructor(os: BovineOS, options: VMOptions) {
        this.os = os;
        this.options = options;
        const module = os._module;
        const heapSize = options.heapSize ?? DEFAULT_HEAP_SIZE;
        if (!Number.isSafeInteger(heapSize) || heapSize <= 0 || heapSize > 0xfffff000)
            throw new RangeError("Invalid VM heap size");
        if (options.classpath.includes("\0")) throw new TypeError("Classpath contains a NUL character");
        let failure = "";
        this.stderr = bytes => { failure += new TextDecoder().decode(bytes); };
        const path = new TextEncoder().encode(options.classpath);
        const classpath = module._malloc(path.length + 1);
        maybeOutOfMemory(classpath);
        try {
            module.HEAPU8.set(path, classpath);
            module.HEAPU8[classpath + path.length] = 0;
            this.callbacks.push(module.addFunction(this.onStdout.bind(this), 'viii'));
            this.callbacks.push(module.addFunction(this.onStderr.bind(this), 'viii'));
            this.ptr = module._ffi_create_vm(classpath, heapSize,
                this.callbacks[0]!, this.callbacks[1]!);
            if (!this.ptr) throw new Error(failure || "Failed to create VM");
            this.jitLoopsOnly = options.jitLoopsOnly ?? false;
            if (options.jit !== undefined || this.jitLoopsOnly) this.setJitEnabled(options.jit ?? true);

            this.scheduler = module._ffi_create_rr_scheduler(this.ptr);
            if (!this.scheduler) throw new Error("Failed to create scheduler");
            this.setPreemptionFrequencyUs(options.preemptionFrequencyUs ?? 8000);
            this.sliceStart = performance.now();
            this.primordialThread = this.createThread();
            this.activeThread = this.primordialThread;
            this.stderr = os.options.stderr ?? forwardBytes(x => console.error(x));
            this.stdout = os.options.stdout ?? forwardBytes(x => console.log(x));
        } catch (error) {
            this.dispose();
            if (failure && error instanceof Error && error.message !== failure)
                throw new Error(failure, {cause: error});
            throw error;
        } finally {
            module._free(classpath);
        }
    }

    /** Apply to future method entries on all threads, preserving the current session. */
    setJitEnabled(enabled: boolean): void {
        this._module._ffi_set_jit_enabled(this.ptr, Number(enabled), Number(this.jitLoopsOnly));
    }

    setPreemptionFrequencyUs(us: number) {
        this._module._ffi_set_preemption_frequency_usec(this.scheduler, us);
    }

    private writeOutput(write: (bytes: Uint8Array) => void, bufPointer: number, len: number) {
        if (this.closed) return;
        ++this.outputDepth;
        try {
            write?.(new Uint8Array(this.os._module.HEAPU8.buffer, bufPointer, len));
        } catch {
            // An output hook must never unwind the active Wasm call.
        } finally {
            --this.outputDepth;
        }
    }

    private onStdout(bufPointer: number, len: number) {
        this.writeOutput(this.stdout, bufPointer, len);
    }

    private onStderr(bufPointer: number, len: number) {
        this.writeOutput(this.stderr, bufPointer, len);
    }

    createThread(): BovineThread<Classes> {
        const threadPtr = this._module._ffi_create_thread(this.ptr);
        this.assertLive();
        if (!threadPtr) throw new Error("Failed to create VM thread");
        const thread = new BovineThread(this, threadPtr);
        return thread;
    }

    getActiveThread() {
        this.assertLive();
        return this.activeThread;
    }

    // Called directly from WASM, intending to call a native function with the given arguments. If the return value is
    // -1 then execution of the method completed and proceeded synchronously. Otherwise, the return value is a handle
    // to the Promise object which should be awaited upon before the thread is re-scheduled.
    jsNativeEntry(threadPtr: number, methodPtr: number, nativeID: number, argsPtr: number): number {
        void threadPtr;
        void methodPtr;
        void nativeID;
        void argsPtr;
        return 0;  // TODO
    }

    /**
     * Set the active thread to which all methods will be scheduled. If null, the first thread created will be the
     * active thread.
     * @param thread
     */
    setActiveThread(thread: BovineThread<Classes> | null) {
        this.assertLive();
        if (thread === null) {
            this.activeThread = this.primordialThread;
        } else if (thread.vm !== this) {
            throw new Error("Thread is not associated with this VM");
        } else {
            this.activeThread = thread;
        }
    }

    getClassForDescriptor(classdesc: number): any {
        this.assertLive();
        if (this.namedClasses.has(classdesc)) {
            return this.namedClasses.get(classdesc);
        }

        const made = createClassImpl(this, classdesc);
        this.namedClasses.set(classdesc, made);
        return made;
    }

    createHandle(ptr: number, overrideStringConversion = false): BaseHandle | string | null {
        this.assertLive();
        if (ptr === 0) return null;
        const module = this._module;

        if (!overrideStringConversion && module._ffi_is_string(ptr)) {  // Convert to a JS string
            const chars = module._ffi_get_string_data(ptr);
            const length = module._ffi_get_string_len(ptr);
            const coder = module._ffi_get_string_coder(ptr);
            enum Coder { STRING_CODER_LATIN1 = 0, STRING_CODER_UTF16 = 1 }
            // Return JVM code units directly. TextDecoder('latin1') maps
            // control characters through Windows-1252 and UTF-16 strips BOMs.
            const units = coder === Coder.STRING_CODER_LATIN1
                ? new Uint8Array(module.HEAPU8.buffer, chars, length)
                : new Uint16Array(module.HEAPU8.buffer, chars, length / 2);
            let result = "";
            for (let i = 0; i < units.length; i += 8192) {
                result += String.fromCharCode(...units.subarray(i, i + 8192));
            }
            return result;
        }

        let handleIndex = module._make_js_handle(this.ptr, ptr);
        let classdesc = module._ffi_get_classdesc(ptr);

        const clazz = this.getClassForDescriptor(classdesc);
        const handle = Object.create(clazz.prototype);  // do this to avoid calling the constructor
        handle.vm = this;
        handle.handleIndex = handleIndex;

        this.handleRegistry.register(handle, handleIndex, this.unregistrationTokens[handleIndex] ??= {});

        return handle;
    }

    throwThreadException() {
        let ptr = this._module._ffi_get_current_exception(this.activeThread.ptr);
        if (!ptr) {
            return;
        }
        const handle = this.createHandle(ptr);
        this._module._ffi_clear_current_exception(this.activeThread.ptr);
        throw handle;
    }

    private classPointer(name: string): number {
        const module = this._module;
        const bytes = new TextEncoder().encode(name);
        const namePtr = module._malloc(bytes.length + 1);
        maybeOutOfMemory(namePtr);
        try {
            module.HEAPU8.set(bytes, namePtr);
            module.HEAPU8[namePtr + bytes.length] = 0;
            const descriptor = module._ffi_get_class(this.activeThread.ptr, namePtr);
            if (!descriptor) {
                this.throwThreadException();
                throw new Error("Class not found: " + name);
            }
            return descriptor;
        } finally {
            module._free(namePtr);
        }
    }

    isInstance(value: BaseHandle, name: string): boolean {
        const descriptor = this.classPointer(name);
        return !!this._module._ffi_instanceof(ptr(value), descriptor);
    }

    loadClass<C extends ValidClassName<Classes>>(name: C): LoadClass<C> {
        return this.getClassForDescriptor(this.classPointer(name));
    }

    scheduler: number = 0;
    private timeout?: ReturnType<typeof setTimeout>;
    private deadline = Infinity;
    private queued = false;
    private sliceStart = 0;
    private pending = new Map<number, Map<number, (completed: boolean) => void>>();

    // Resolve only the FIFO head of each Java thread. Pending calls keep
    // their original promise until completion, including across long sleeps.
    private flushReady() {
        for (const [thread, queue] of this.pending) {
            for (const [record, finish] of queue) {
                if (!this._module._ffi_rr_record_is_ready(record)) break;
                queue.delete(record);
                finish(true);
            }
            if (!queue.size) this.pending.delete(thread);
        }
    }

    private step = () => {
        if (this.closed) return; // already-queued microtask
        this.queued = false;
        this.timeout = undefined;
        this.deadline = Infinity;
        const status = this._module._ffi_rr_scheduler_step(this.scheduler);
        if (this.closed) return; // disposed from an output hook
        this.flushReady();
        if (status !== 0) {
            // The unsigned microsecond count crosses the Wasm boundary as i32.
            this.scheduleTimeout(this._module._ffi_rr_scheduler_wait_for_us(this.scheduler) >>> 0);
        }
    };

    // Coalesce runnable calls into a short slice without imposing browser
    // timer clamping on each Java invocation. Yield periodically for UI and
    // other events. A newly runnable thread can preempt an existing sleep.
    scheduleTimeout(waitUs = 0) {
        if (this.closed || this.queued) return;
        const now = performance.now();
        const delay = Math.ceil(waitUs / 1000);
        if (this.timeout !== undefined) {
            if (this.deadline <= now + delay) return;
            clearTimeout(this.timeout);
            this.timeout = undefined;
        }
        if (delay === 0 && now - this.sliceStart < 8) {
            this.queued = true;
            queueMicrotask(this.step);
        } else {
            this.deadline = now + delay;
            this.timeout = setTimeout(() => {
                this.sliceStart = performance.now();
                this.step();
            }, delay);
        }
    }

    scheduleMethod(thread: BovineThread<Classes>, method: MethodInfo, argsPtr: number) {
        const record = this._module._ffi_rr_schedule(thread.ptr, method.methodPointer, argsPtr);
        const queue = this.pending.get(thread.ptr) ?? new Map<number, (completed: boolean) => void>();
        this.pending.set(thread.ptr, queue);
        const waitForResolution = new Promise<boolean>(resolve => queue.set(record, resolve));
        this.scheduleTimeout();
        const cancelResolution = () => {
            const finish = queue.get(record);
            if (!finish) return;
            queue.delete(record);
            if (!queue.size) this.pending.delete(thread.ptr);
            finish(false);
            this.flushReady();
        };
        return { record, waitForResolution, cancelResolution };
    }

    /** Cancel unfinished calls and release this VM. Other VMs on the same OS remain usable. */
    dispose() {
        if (this.closed) return;
        this.closed = true;
        clearTimeout(this.timeout);
        this.timeout = undefined;
        for (const queue of this.pending.values()) {
            for (const finish of queue.values()) finish(false);
            queue.clear();
        }
        this.pending.clear();
        this.namedClasses.clear();
        for (const token of this.unregistrationTokens) {
            if (token) this.handleRegistry.unregister(token);
        }
        this.unregistrationTokens.length = 0;

        const release = () => {
            const module = this.os._module;
            try {
                if (this.ptr) module._ffi_free_vm(this.ptr);
            } finally {
                this.scheduler = 0;
                for (const index of this.callbacks) module.removeFunction(index);
                this.callbacks.length = 0;
            }
        };
        // A stdout/stderr hook runs inside the VM. Wait for its Wasm
        // stack to unwind before freeing frames or removing the callback.
        if (this.outputDepth) queueMicrotask(release);
        else release();
    }
}

// Native field layouts are compiled against a specific java.base release.
// Keep each image at a distinct URL, including its version-specific policies.
function runtimeFilesFor(version: number): string[] {
    if (version !== 23 && version !== 27) throw new Error("Unsupported JDK image " + version);
    const home = "jdk" + version;
    const files = [home + "/lib/modules", home + "/conf/security/java.security", home + ".jar"];
    if (version === 23) files.push(home + "/lib/security/default.policy", home + "/conf/security/java.policy");
    return files;
}

const TOTAL_BYTES = 1 << 26;

/**
 * Create a Bovine operating system, which may be inhabited by multiple independent Bovine VMs.
 * @param options Creation options.
 */
export async function makeBovineOS(options: BovineOSOptions): Promise<BovineOS> {
    const wasmUrl = options.wasmLocation;
    const runtimeUrl = options.runtimeUrl;
    const runtimeFiles = options.additionalRuntimeFiles;

    const module = await MainModuleFactory({
        locateFile: (path: string) => {
            if (path.endsWith(".wasm") && wasmUrl) {
                return wasmUrl;
            }
            return path;
        }
    });

    let totalLoaded = 0;
    const version = module._ffi_jdk_version?.() ?? 23; // Older builds only support the 23 image.
    const filesNeeded = [...runtimeFilesFor(version), ...runtimeFiles];
    // Spawn fetch requests
    const requests = filesNeeded.map(async (file) => {
        const response = await fetch(`${runtimeUrl}/${file}`, options.fetchParams ?? {
            method: 'GET',
            headers: {
                'Content-Type': 'application/octet-stream',
            }
        });

        if (!response.ok) throw new Error(`Could not load ${file} (HTTP ${response.status})`);

        // Fetch decodes gzip and Brotli before exposing the body. The wire
        // Content-Length can be smaller than the decoded file, or absent.
        let body = response;
        const progress = options.progress;
        if (progress && response.body) {
            body = new Response(response.body.pipeThrough(new TransformStream<Uint8Array, Uint8Array>({
                transform(chunk, controller) {
                    totalLoaded += chunk.byteLength;
                    progress(totalLoaded, TOTAL_BYTES);
                    controller.enqueue(chunk);
                }
            })));
        }
        return {file, data: new Uint8Array(await body.arrayBuffer())};
    });

    const results = await Promise.all(requests);

    let existingFolders: Set<string> = new Set();
    let existingFiles: Set<string> = new Set();

    // Add to file system
    results.forEach(({file, data}) => {
        // make directories up to last /
        while (file[0] == '.') file = file.substring(1);
        if (existingFiles.has(file)) {
            return;
        }
        existingFiles.add(file);
        if (!file)
            throw new Error("Invalid file name: " + file)
        for (let i = 1; i < file.length; i++) {
            if (file[i] === '/') {
                const dir = file.substring(0, i);
                if (!existingFolders.has(dir)) {
                    module.FS.mkdir(dir, 0o777);
                    existingFolders.add(dir)
                }
            }
        }
        module.FS.writeFile(file, data);
    });

    return new BovineOS(options, module);
}
