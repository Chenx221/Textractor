// godot4_hook.cc
// Experimental text hooks for 64-bit Godot 4
// 用Godot的vn还挺难找的 :(
// Tested: 借金天国 (RJ01686534) (Godot Engine v4.6.3.stable.shakkin)

#include "../engine.h"
#include "../main.h"
#include "../texthook.h"

#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace Engine
{
namespace
{
	struct SectionInfo
	{
		std::string name;
		uint32_t va = 0;
		uint32_t vsize = 0;
		const uint8_t* ptr = nullptr;
	};

	struct FuncRange
	{
		uint32_t begin = 0;
		uint32_t end = 0;
	};

	struct Godot4Module
	{
		HMODULE module = nullptr;
		const uint8_t* base = nullptr;
		size_t imageSize = 0;
		std::vector<SectionInfo> sections;
		std::vector<FuncRange> funcs;

		const SectionInfo* Find(const char* name) const
		{
			for (const auto& s : sections)
				if (s.name == name) return &s;
			return nullptr;
		}

		bool IsExecutable(uintptr_t addr) const
		{
			const SectionInfo* text = Find(".text");
			if (!text || !base) return false;
			const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(base);
			if (addr < baseAddr + text->va || addr >= baseAddr + text->va + text->vsize) return false;
			return true;
		}

		uint32_t FunctionStartContaining(uint32_t rva) const
		{
			size_t lo = 0, hi = funcs.size();
			while (lo < hi)
			{
				const size_t mid = lo + (hi - lo) / 2;
				if (funcs[mid].begin <= rva) lo = mid + 1;
				else hi = mid;
			}
			if (lo == 0) return 0;
			const FuncRange& f = funcs[lo - 1];
			return rva < f.end ? f.begin : 0;
		}

		const FuncRange* FindFuncByStart(uint32_t begin) const
		{
			for (const auto& f : funcs)
				if (f.begin == begin) return &f;
			return nullptr;
		}
	};

	bool InitModule(Godot4Module& m)
	{
		m.module = GetModuleHandleW(nullptr);
		if (!m.module) return false;
		m.base = reinterpret_cast<const uint8_t*>(m.module);
		const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m.base);
		if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
		const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(m.base + dos->e_lfanew);
		if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
		m.imageSize = nt->OptionalHeader.SizeOfImage;
		const IMAGE_SECTION_HEADER* first = IMAGE_FIRST_SECTION(nt);
		for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
		{
			const IMAGE_SECTION_HEADER& sh = first[i];
			char name[9] = {};
			memcpy(name, sh.Name, 8);
			SectionInfo s;
			s.name = name;
			s.va = sh.VirtualAddress;
			s.vsize = sh.Misc.VirtualSize ? sh.Misc.VirtualSize : sh.SizeOfRawData;
			s.ptr = m.base + sh.VirtualAddress;
			m.sections.push_back(s);
		}

		const SectionInfo* pdata = m.Find(".pdata");
		if (pdata && pdata->ptr && pdata->vsize >= 12)
		{
			const uint32_t count = pdata->vsize / 12;
			m.funcs.reserve(count);
			for (uint32_t i = 0; i < count; ++i)
			{
				uint32_t b = 0, e = 0;
				memcpy(&b, pdata->ptr + i * 12, 4);
				memcpy(&e, pdata->ptr + i * 12 + 4, 4);
				if (b && e > b && e <= m.imageSize)
					m.funcs.push_back({ b, e });
			}
			std::sort(m.funcs.begin(), m.funcs.end(), [](const FuncRange& a, const FuncRange& b) { return a.begin < b.begin; });
		}
		return m.Find(".text") != nullptr;
	}

	int DetectGodotMinorVersion(const Godot4Module& m)
	{
		static const char needle[] = "Godot Engine ";
		const size_t needleLen = sizeof(needle) - 1;
		if (!m.base || m.imageSize <= needleLen + 8) return 0;
		for (size_t i = 0; i + needleLen + 8 < m.imageSize; ++i)
		{
			if (memcmp(m.base + i, needle, needleLen) != 0) continue;
			const char* p = reinterpret_cast<const char*>(m.base + i + needleLen);
			if (*p == 'v' || *p == 'V') ++p;
			if (*p < '0' || *p > '9') continue;
			while (*p >= '0' && *p <= '9') ++p;
			if (*p != '.') continue;
			++p;
			int minor = 0;
			bool found = false;
			while (*p >= '0' && *p <= '9')
			{
				minor = minor * 10 + (*p - '0');
				found = true;
				++p;
			}
			if (found && minor > 0) return minor;
		}
		return 0;
	}

	std::vector<uint32_t> FindLiteralStarts(const Godot4Module& m, const char* needle)
	{
		std::vector<uint32_t> out;
		const size_t len = strlen(needle);
		for (const char* secName : { ".rdata", ".data" })
		{
			const SectionInfo* sec = m.Find(secName);
			if (!sec || !sec->ptr || sec->vsize < len) continue;
			const uint8_t* data = sec->ptr;
			const size_t size = sec->vsize;
			size_t pos = 0;
			while (pos + len <= size)
			{
				const uint8_t* hit = reinterpret_cast<const uint8_t*>(memchr(data + pos, static_cast<unsigned char>(needle[0]), size - pos - len + 1));
				if (!hit) break;
				const size_t at = hit - data;
				if (memcmp(data + at, needle, len) == 0)
				{
					size_t start = at;
					while (start > 0 && data[start - 1] != 0) --start;
					const uint32_t rva = sec->va + static_cast<uint32_t>(start);
					if (std::find(out.begin(), out.end(), rva) == out.end()) out.push_back(rva);
				}
				pos = at + 1;
			}
		}
		return out;
	}

	std::vector<uint32_t> FunctionsReferencingLiteral(const Godot4Module& m, const char* literal)
	{
		std::vector<uint32_t> funcs;
		const std::vector<uint32_t> starts = FindLiteralStarts(m, literal);
		if (starts.empty()) return funcs;
		const SectionInfo* text = m.Find(".text");
		if (!text || !text->ptr) return funcs;
		const uint8_t* code = text->ptr;
		for (uint32_t i = 0; i + 6 <= text->vsize; ++i)
		{
			if (code[i] != 0x8D) continue;
			const uint8_t modrm = code[i + 1];
			if ((modrm & 0xC7) != 0x05) continue; // lea reg, [rip + disp32]
			int32_t disp = 0;
			memcpy(&disp, code + i + 2, 4);
			const uint32_t target = static_cast<uint32_t>(static_cast<int64_t>(text->va) + i + 6 + disp);
			if (std::find(starts.begin(), starts.end(), target) == starts.end()) continue;
			const uint32_t fn = m.FunctionStartContaining(text->va + i);
			if (fn && std::find(funcs.begin(), funcs.end(), fn) == funcs.end()) funcs.push_back(fn);
		}
		return funcs;
	}

	std::vector<uint32_t> FindDirectCallers(const Godot4Module& m, uint32_t targetRva)
	{
		std::vector<uint32_t> callers;
		const SectionInfo* text = m.Find(".text");
		if (!text || !text->ptr) return callers;
		const uint8_t* code = text->ptr;
		for (uint32_t i = 0; i + 5 <= text->vsize; ++i)
		{
			if (code[i] != 0xE8) continue;
			int32_t rel = 0;
			memcpy(&rel, code + i + 1, 4);
			const uint32_t target = static_cast<uint32_t>(static_cast<int64_t>(text->va) + i + 5 + rel);
			if (target != targetRva) continue;
			const uint32_t fn = m.FunctionStartContaining(text->va + i);
			if (fn && std::find(callers.begin(), callers.end(), fn) == callers.end()) callers.push_back(fn);
		}
		return callers;
	}

	uintptr_t LocateGetProcEntry(const Godot4Module& m)
	{
		const std::vector<uint32_t> funcs = FunctionsReferencingLiteral(m, "Attempt to get non-existent interface function");
		if (funcs.size() != 1) return 0;
		const uint32_t anchorFunc = funcs[0];
		const std::vector<uint32_t> callers = FindDirectCallers(m, anchorFunc);
		if (callers.empty())
		{
			return reinterpret_cast<uintptr_t>(m.base) + anchorFunc;
		}
		uint32_t best = 0;
		uint32_t bestSize = 0xFFFFFFFFu;
		for (uint32_t caller : callers)
		{
			const FuncRange* f = m.FindFuncByStart(caller);
			const uint32_t size = f ? f->end - f->begin : 0xFFFFFFFFu;
			if (size < bestSize)
			{
				bestSize = size;
				best = caller;
			}
		}
		return best ? reinterpret_cast<uintptr_t>(m.base) + best : 0;
	}

	void* ExtractMethodFunctionPointer(const Godot4Module& m, void* methodBindPtr, uintptr_t* outOffset = nullptr)
	{
		if (!methodBindPtr) return nullptr;
		const uintptr_t mb = reinterpret_cast<uintptr_t>(methodBindPtr);
		for (uintptr_t off = 0x10; off <= 0x58; off += 8)
		{
			uintptr_t p = 0;
			memcpy(&p, reinterpret_cast<const void*>(mb + off), sizeof(p));
			if (!m.IsExecutable(p)) continue;
			const uint32_t rva = static_cast<uint32_t>(p - reinterpret_cast<uintptr_t>(m.base));
			if (m.FunctionStartContaining(rva) == rva)
			{
				if (outOffset) *outOffset = off;
				return reinterpret_cast<void*>(p);
			}
		}
		return nullptr;
	}

	struct StringName
	{
		void* data;
	};

	using GetProcFn = void* (__fastcall*)(const char*);
	using GetMethodBindFn = void* (__fastcall*)(const void*, const void*, int64_t);
	using GetClassTagFn = void* (__fastcall*)(const void*);
	using StringNameLatin1Fn = void (__fastcall*)(void*, const char*, int);

	struct Godot4Api
	{
		GetMethodBindFn getMethodBind = nullptr;
		GetClassTagFn getClassTag = nullptr;
		StringNameLatin1Fn stringNameLatin1 = nullptr;
	};

	bool MakeStaticStringName(const Godot4Api& api, const char* name, StringName& out)
	{
		out.data = nullptr;
		if (!api.stringNameLatin1) return false;
		api.stringNameLatin1(&out, name, 1);
		return out.data != nullptr;
	}

	void* ResolveClassMethod(const Godot4Module& m, const Godot4Api& api, const char* className, const char* methodName,
		uint32_t primaryHash, uint32_t secondaryHash = 0)
	{
		StringName cls{}, method{};
		if (!MakeStaticStringName(api, className, cls) || !MakeStaticStringName(api, methodName, method))
			return nullptr;
		const uint32_t hashes[2] = { primaryHash, secondaryHash };
		for (uint32_t h : hashes)
		{
			if (!h) continue;
			void* mb = api.getMethodBind(&cls, &method, static_cast<int64_t>(h));
			if (!mb) continue;
			uintptr_t off = 0;
			if (void* fn = ExtractMethodFunctionPointer(m, mb, &off))
			{
				//ConsoleOutput("Textractor: ClassDB %s.%s fn=0x%p", className, methodName, fn);
				return fn;
			}
			ConsoleOutput("Textractor: ClassDB %s.%s mb=%p has no code pointer in header (hash 0x%08X)",
				className, methodName, mb, h);
		}
		return nullptr;
	}

	constexpr int kPushaRdxOffMinus4 = -0x28;
	constexpr int kPushaR8OffMinus4 = -0x50; 
	constexpr int kPushaR9OffMinus4 = -0x58; 
	constexpr int kPushaRcxOffMinus4 = -0x20;
	constexpr size_t kMaxWcharCount = 8192;
	thread_local wchar_t g_textBuffer[kMaxWcharCount];

	int g_godot4MinorVersion = 0;

	HANDLE g_godot4Thread = nullptr;
	HANDLE g_godot4StopEvent = nullptr;
	HMODULE g_godot4ModulePin = nullptr;

	bool StopRequested()
	{
		return g_godot4StopEvent && WaitForSingleObject(g_godot4StopEvent, 0) == WAIT_OBJECT_0;
	}

	bool WaitOrStop(DWORD ms)
	{
		if (!g_godot4StopEvent)
		{
			Sleep(ms);
			return false;
		}
		return WaitForSingleObject(g_godot4StopEvent, ms) == WAIT_OBJECT_0;
	}

	DWORD ConvertGodotUtf32(const char32_t* src, wchar_t* dst, size_t cap)
	{
		if (!src || !dst || cap < 2) return 0;
		size_t o = 0;
		for (size_t i = 0; i < cap && src[i] != 0; ++i)
		{
			uint32_t cp = static_cast<uint32_t>(src[i]);
			if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
			if (cp <= 0xFFFF)
			{
				if (o + 1 >= cap) break;
				dst[o++] = static_cast<wchar_t>(cp);
			}
			else if (cp <= 0x10FFFF)
			{
				if (o + 2 >= cap) break;
				cp -= 0x10000;
				dst[o++] = static_cast<wchar_t>(0xD800 + (cp >> 10));
				dst[o++] = static_cast<wchar_t>(0xDC00 + (cp & 0x3FF));
			}
			else
			{
				if (o + 1 >= cap) break;
				dst[o++] = static_cast<wchar_t>(0xFFFD);
			}
		}
		dst[o] = 0;
		return static_cast<DWORD>(o * sizeof(wchar_t));
	}

	const char32_t* ReadStringNameUtf32(uintptr_t stringNamePtr)
	{
		if (!stringNamePtr) return nullptr;
		const uintptr_t dataPtr = *reinterpret_cast<const uintptr_t*>(stringNamePtr);
		if (!dataPtr) return nullptr;
		const size_t nameOffset = (g_godot4MinorVersion >= 5) ? 0x8 : 0x10;
		const void* nameStringField = reinterpret_cast<const uint8_t*>(dataPtr) + nameOffset;
		return *reinterpret_cast<const char32_t* const*>(nameStringField);
	}

	uint64_t HashTranslationGroup(uintptr_t domain, uintptr_t context)
	{
		uint64_t hash = 14695981039346656037ULL;
		hash ^= static_cast<uint64_t>(domain);
		hash *= 1099511628211ULL;
		hash ^= static_cast<uint64_t>(context);
		hash *= 1099511628211ULL;
		return hash ? hash : 1;
	}

	bool LooksLikeBbcodeTag(const wchar_t* tag, size_t len)
	{
		if (len == 0) return false;
		size_t p = 0;
		if (tag[0] == L'/')
		{
			p = 1;
			if (p == len) return false;
		}
		const wchar_t first = tag[p];
		const bool alpha = (first >= L'a' && first <= L'z') || (first >= L'A' && first <= L'Z');
		if (!alpha) return false;
		while (p < len)
		{
			const wchar_t c = tag[p];
			if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
				(c >= L'0' && c <= L'9') || c == L'_' || c == L'-')
				++p;
			else
				break;
		}
		if (p == len) return true;
		const wchar_t c = tag[p];
		return c == L'=' || c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
	}

	bool TagIs(const wchar_t* tag, size_t len, const wchar_t* name)
	{
		const size_t nameLen = wcslen(name);
		return len == nameLen && _wcsnicmp(tag, name, nameLen) == 0;
	}

	bool FilterRichTextBbcode(void* data, DWORD* size, HookParam*, BYTE)
	{
		if (!data || !size || *size < sizeof(wchar_t)) return false;
		wchar_t* text = reinterpret_cast<wchar_t*>(data);
		const size_t len = *size / sizeof(wchar_t);
		size_t out = 0;
		for (size_t i = 0; i < len;)
		{
			if (text[i] == L'[')
			{
				size_t close = i + 1;
				while (close < len && close - i <= 128 && text[close] != L']') ++close;
				if (close < len && text[close] == L']')
				{
					const wchar_t* tag = text + i + 1;
					const size_t tagLen = close - i - 1;
					if (TagIs(tag, tagLen, L"lb"))
					{
						text[out++] = L'[';
						i = close + 1;
						continue;
					}
					if (TagIs(tag, tagLen, L"rb"))
					{
						text[out++] = L']';
						i = close + 1;
						continue;
					}
					if (TagIs(tag, tagLen, L"br"))
					{
						text[out++] = L'\n';
						i = close + 1;
						continue;
					}
					if (LooksLikeBbcodeTag(tag, tagLen))
					{
						i = close + 1;
						continue;
					}
				}
			}
			text[out++] = text[i++];
		}
		*size = static_cast<DWORD>(out * sizeof(wchar_t));
		return out > 0;
	}

	// void Class::set_text(const String &p_text): RCX=this, RDX=&String
	void GodotStringArgTextFun(uint64_t stack, HookParam*, BYTE, uint64_t* data, uint64_t* split, DWORD* len)
	{
		const uintptr_t stringPtr = *reinterpret_cast<const uintptr_t*>(stack + kPushaRdxOffMinus4);
		const char32_t* utf32 = nullptr;
		if (stringPtr)
			utf32 = *reinterpret_cast<const char32_t* const*>(stringPtr);
		const DWORD bytes = ConvertGodotUtf32(utf32, g_textBuffer, kMaxWcharCount);
		*data = reinterpret_cast<uint64_t>(g_textBuffer);
		*split = *reinterpret_cast<const uintptr_t*>(stack + kPushaRcxOffMinus4);
		*len = bytes;
	}

	// String Object::tr(const StringName &p_message, const StringName &p_context) const
	void GodotObjectTrTextFun(uint64_t stack, HookParam*, BYTE, uint64_t* data, uint64_t* split, DWORD* len)
	{
		const uintptr_t messagePtr = *reinterpret_cast<const uintptr_t*>(stack + kPushaR8OffMinus4);
		const char32_t* utf32 = ReadStringNameUtf32(messagePtr);
		const DWORD bytes = ConvertGodotUtf32(utf32, g_textBuffer, kMaxWcharCount);
		const uintptr_t objectThis = *reinterpret_cast<const uintptr_t*>(stack + kPushaRdxOffMinus4);
		*data = reinterpret_cast<uint64_t>(g_textBuffer);
		*split = objectThis;
		*len = bytes;
	}

	// StringName TranslationDomain/Server::translate(const StringName &p_message, const StringName &p_context) const
	void GodotTranslateTextFun(uint64_t stack, HookParam*, BYTE, uint64_t* data, uint64_t* split, DWORD* len)
	{
		const uintptr_t messagePtr = *reinterpret_cast<const uintptr_t*>(stack + kPushaR8OffMinus4);
		const char32_t* utf32 = ReadStringNameUtf32(messagePtr);
		const DWORD bytes = ConvertGodotUtf32(utf32, g_textBuffer, kMaxWcharCount);
		*data = reinterpret_cast<uint64_t>(g_textBuffer);
		const uintptr_t domainThis = *reinterpret_cast<const uintptr_t*>(stack + kPushaRdxOffMinus4);
		uintptr_t contextData = 0;
		const uintptr_t contextPtr = *reinterpret_cast<const uintptr_t*>(stack + kPushaR9OffMinus4);
		if (contextPtr)
			contextData = *reinterpret_cast<const uintptr_t*>(contextPtr);
		*split = contextData
			? static_cast<uintptr_t>(HashTranslationGroup(domainThis, contextData))
			: domainThis;
		*len = bytes;
	}

	bool WaitForOwnedWindow(DWORD timeoutMs)
	{
		struct Context { DWORD pid; bool found; } ctx{ GetCurrentProcessId(), false };
		const ULONGLONG start = GetTickCount64();
		for (;;)
		{
			if (StopRequested()) return false;
			ctx.found = false;
			EnumWindows([](HWND hWnd, LPARAM lp) -> BOOL
			{
				Context* c = reinterpret_cast<Context*>(lp);
				DWORD pid = 0;
				GetWindowThreadProcessId(hWnd, &pid);
				if (pid == c->pid)
				{
					RECT rc{};
					if (GetWindowRect(hWnd, &rc) && rc.right > rc.left && rc.bottom > rc.top)
					{
						c->found = true;
						return FALSE;
					}
				}
				return TRUE;
			}, reinterpret_cast<LPARAM>(&ctx));
			if (ctx.found) return true;
			if (GetTickCount64() - start > timeoutMs) return false;
			if (WaitOrStop(10)) return false;
		}
	}

	struct Godot4HookState
	{
		Godot4Module module;
		int minor = 0;
		uintptr_t getProc = 0;
	};

	void InstallTextHook(const Godot4HookState& st, void* fn, const char* name, int textArgKind, bool bbcodeFilter = false)
	{
		if (StopRequested()) return;
		if (!fn)
		{
			ConsoleOutput("Textractor: failed to resolve %s", name);
			return;
		}
		HookParam hp = {};
		hp.address = reinterpret_cast<uint64_t>(fn);
		hp.offset = kPushaRdxOffMinus4;
		hp.type = USING_STRING | USING_UNICODE | USING_SPLIT;
		if (textArgKind == 0)
			hp.split = kPushaRcxOffMinus4;
		else if (textArgKind == 1)
			hp.split = kPushaR9OffMinus4;
		else
			hp.split = kPushaRdxOffMinus4;
		if (bbcodeFilter)
			hp.filter_fun = FilterRichTextBbcode;
		hp.text_fun = textArgKind == 0 ? GodotStringArgTextFun
			: textArgKind == 1 ? GodotTranslateTextFun
			: GodotObjectTrTextFun;
		NewHook(hp, name);
		const uintptr_t rva = reinterpret_cast<uintptr_t>(fn) - reinterpret_cast<uintptr_t>(st.module.base);
		ConsoleOutput("Textractor: hooked %s at 0x%p (RVA 0x%llX)", name, fn, static_cast<unsigned long long>(rva));
	}

	DWORD WINAPI Godot4HookThread(LPVOID param)
	{
		Godot4HookState* st = reinterpret_cast<Godot4HookState*>(param);
		auto finish = [&]() -> DWORD
		{
			delete st;
			return 0;
		};
		if (StopRequested()) return finish();

		if (!WaitForOwnedWindow(30000))
		{
			if (StopRequested()) return finish();
			ConsoleOutput("Textractor: no main window detected, trying GDExtension interface anyway");
			if (WaitOrStop(1000)) return finish();
		}

		GetProcFn getProc = reinterpret_cast<GetProcFn>(st->getProc);
		void* getMethodBindPtr = nullptr;
		for (int i = 0; i < 1500 && !getMethodBindPtr; ++i)
		{
			if (StopRequested()) return finish();
			getMethodBindPtr = getProc("classdb_get_method_bind");
			if (!getMethodBindPtr && WaitOrStop(20)) return finish();
		}
		if (!getMethodBindPtr)
		{
			ConsoleOutput("Textractor: classdb_get_method_bind unavailable, skipping hooks");
			return finish();
		}
		Godot4Api api;
		api.getMethodBind = reinterpret_cast<GetMethodBindFn>(getMethodBindPtr);
		api.getClassTag = reinterpret_cast<GetClassTagFn>(getProc("classdb_get_class_tag"));
		api.stringNameLatin1 = reinterpret_cast<StringNameLatin1Fn>(getProc("string_name_new_with_latin1_chars"));
		if (!api.stringNameLatin1)
		{
			ConsoleOutput("Textractor: StringName GDExtension API unavailable, skipping hooks");
			return finish();
		}

		if (api.getClassTag)
		{
			StringName label{}, node{};
			const bool haveSentinels = MakeStaticStringName(api, "Label", label) && MakeStaticStringName(api, "Node", node);
			for (int i = 0; i < 1000 && haveSentinels; ++i)
			{
				if (StopRequested()) return finish();
				if (api.getClassTag(&label) && api.getClassTag(&node)) break;
				if (WaitOrStop(10)) return finish();
			}
			if (WaitOrStop(50)) return finish();
		}
		if (StopRequested()) return finish();

		constexpr uint32_t kHashSingleStringSetter = 83702148u; // MethodInfo::get_compatibility_hash for (String)
		constexpr uint32_t kHashTranslateNew = 1829228469u;     // StringName translate(StringName, StringName=StringName())
		constexpr uint32_t kHashTranslateOld = 58037827u;
		constexpr uint32_t kHashObjectTrNew = 1195764410u;      // String tr(StringName, StringName=StringName())
		constexpr uint32_t kHashObjectTrOld = 2475554935u;

		const int minor = st->minor;
		InstallTextHook(*st, ResolveClassMethod(st->module, api, "Label", "set_text", kHashSingleStringSetter),
			"Godot4_Label_set_text", 0);
		InstallTextHook(*st, ResolveClassMethod(st->module, api, "RichTextLabel", "set_text", kHashSingleStringSetter),
			"Godot4_RichTextLabel_set_text", 0, true);
		InstallTextHook(*st, ResolveClassMethod(st->module, api, "RichTextLabel", "append_text", kHashSingleStringSetter),
			"Godot4_RichTextLabel_append_text", 0, true);
		// InstallTextHook(*st, ResolveClassMethod(st->module, api, "Label3D", "set_text", kHashSingleStringSetter),
		// 	"Godot4_Label3D_set_text", 0);
		// InstallTextHook(*st, ResolveClassMethod(st->module, api, "TextMesh", "set_text", kHashSingleStringSetter),
		// 	"Godot4_TextMesh_set_text", 0);

		// InstallTextHook(*st, ResolveClassMethod(st->module, api, "Object", "tr",
		// 	minor >= 4 ? kHashObjectTrNew : kHashObjectTrOld,
		// 	minor >= 4 ? kHashObjectTrOld : kHashObjectTrNew),
		// 	"Godot4_Object_tr", 2, true);

		if (minor >= 4)
		{
			void* fn = ResolveClassMethod(st->module, api, "TranslationDomain", "translate",
				minor >= 4 ? kHashTranslateNew : kHashTranslateOld, kHashTranslateOld);
			if (!fn)
				fn = ResolveClassMethod(st->module, api, "TranslationDomain", "translate", kHashTranslateOld, 0);
			InstallTextHook(*st, fn, "Godot4_TranslationDomain_translate", 1, true);
		}
		else
		{
			void* fn = ResolveClassMethod(st->module, api, "TranslationServer", "translate",
				kHashTranslateOld, kHashTranslateNew);
			InstallTextHook(*st, fn, "Godot4_TranslationServer_translate", 1, true);
		}

		return finish();
	}

	void ShutdownGodot4HookThread()
	{
		if (!g_godot4Thread && !g_godot4StopEvent) return;
		if (g_godot4StopEvent) SetEvent(g_godot4StopEvent);
		bool exited = true;
		if (g_godot4Thread)
		{
			exited = WaitForSingleObject(g_godot4Thread, 5000) == WAIT_OBJECT_0;
			if (exited)
			{
				CloseHandle(g_godot4Thread);
				g_godot4Thread = nullptr;
			}
			else
			{
				ConsoleOutput("Textractor: hook thread did not stop within 5s, keeping module pinned");
			}
		}
		if (exited)
		{
			if (g_godot4StopEvent)
			{
				CloseHandle(g_godot4StopEvent);
				g_godot4StopEvent = nullptr;
			}
			if (g_godot4ModulePin)
			{
				HMODULE pin = g_godot4ModulePin;
				g_godot4ModulePin = nullptr;
				FreeLibrary(pin);
			}
		}
	}
}

bool InsertGodot4SignatureFreeHooks_X64()
{
	Godot4Module m;
	if (!InitModule(m)) return false;
	const int minor = DetectGodotMinorVersion(m);
	if (FindLiteralStarts(m, "string_name_new_with_latin1_chars").empty())
	{
		ConsoleOutput("Textractor: GDExtension StringName constructors not available, skipping hooks");
		return false;
	}
	const uintptr_t getProc = LocateGetProcEntry(m);
	if (!getProc)
	{
		ConsoleOutput("Textractor: gdextension_get_proc_address not found, skipping hooks");
		return false;
	}

	g_godot4MinorVersion = minor;
	ConsoleOutput("Textractor: detected Godot Engine 4.%d, starting hook", minor);
	auto* st = new Godot4HookState();
	st->module = std::move(m);
	st->minor = minor;
	st->getProc = getProc;
	g_godot4StopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (!g_godot4StopEvent)
	{
		delete st;
		ConsoleOutput("Textractor: failed to create stop event");
		return false;
	}

	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
		reinterpret_cast<LPCWSTR>(&InsertGodot4SignatureFreeHooks_X64), &g_godot4ModulePin);
	g_godot4Thread = CreateThread(nullptr, 0, Godot4HookThread, st, 0, nullptr);
	if (!g_godot4Thread)
	{
		CloseHandle(g_godot4StopEvent);
		g_godot4StopEvent = nullptr;
		if (g_godot4ModulePin)
		{
			HMODULE pin = g_godot4ModulePin;
			g_godot4ModulePin = nullptr;
			FreeLibrary(pin);
		}
		delete st;
		ConsoleOutput("Textractor: failed to create hook resolution thread");
		return false;
	}
	return true;
}

void ShutdownGodot4SignatureFreeHooks_X64()
{
	ShutdownGodot4HookThread();
}
} // namespace Engine
