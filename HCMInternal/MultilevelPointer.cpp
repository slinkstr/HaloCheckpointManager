#include "pch.h"
#include "MultilevelPointer.h"
#include "ModuleCache.h"
#include "WindowsUtilities.h"
#include <TlHelp32.h>

// static, only needs to be set once
void* MultilevelPointerSpecialisation::ExeOffset::mEXEAddress = nullptr;
std::stringstream MultilevelPointer::mLastError = static_cast<std::stringstream&&>(std::stringstream{} << "No error set"); //https://stackoverflow.com/questions/21924156/how-to-initialize-a-stdstringstream





bool MultilevelPointer::dereferencePointer(const void* const& base, const std::vector<int64_t>& offsets, uintptr_t* resolvedOut) const
{
	uintptr_t baseAddress = (uintptr_t)base; //cast to uintptr_t so we can do math to it
	if (offsets.size() > 0)
	{
		for (int i = 0; i < offsets.size(); i++) //skip the first offset since we already handled it
		{

			if (i == 0)
			{
				baseAddress += offsets[0];
			}
			else
			{
				if (IsBadReadPtr((void*)baseAddress, 8)) // check that it's good to read before we read it
				{
					std::ostringstream err;
					
					err << "dereferencing failed during looping of offsets" << std::endl
						<< "base: " << base << std::endl
						<< "offsets index at failure" << i << std::endl
						<< "offsets.size() " << offsets.size() << std::endl;


					uintptr_t debugBaseAddress = (uintptr_t)base;
					for (int j = 0; j <= i; j++)
					{
						if (j == 0)
						{
							debugBaseAddress += offsets[0];
							err << "base += offsets[0]: " << std::hex << debugBaseAddress;
						}
						else if (j != i)
						{
							debugBaseAddress = (uintptr_t) * (void**)debugBaseAddress; // read the value at baseaddress and assign it to base address
							err << "base dereferenced: " << debugBaseAddress << std::endl;
							debugBaseAddress += offsets[j]; // add the offset
							err << "base dereference + offset[" << j << "]: " << debugBaseAddress << std::endl;
						}
						else
						{
							err << "bad read address: " << baseAddress << " at index " << j << " out of " << offsets.size() << std::endl;
						}
					}


					*SetLastErrorByRef() << err.str();
					return false;
				}

				baseAddress = (uintptr_t) * (void**)baseAddress; // read the value at baseaddress and assign it to base address
				baseAddress += offsets[i]; // add the offset
			}

		}
	}

	if (IsBadReadPtr((void*)baseAddress, 8)) // check that it's still good to read now that we're done with it
	{
		std::stringstream offsetInfo;
		for (int i = 0; i < offsets.size(); i++)
		{
			offsetInfo << std::hex << std::format("offset{}: 0x{:X}", i, offsets[i]) << std::endl;
		}
		*SetLastErrorByRef() << "dereferencing failed after looping through offsets" << std::endl
			<< "base: " << base << std::endl
			<< "offsets.size() " << offsets.size() << std::endl
			<< offsetInfo.str() << std::endl
			<< "bad read address: " << baseAddress << std::endl;
		return false;
	}

	* resolvedOut = baseAddress;
	return true;;

}

bool MultilevelPointerSpecialisation::ExeOffset::resolve(uintptr_t* resolvedOut) const
{
	if (!MultilevelPointerSpecialisation::ExeOffset::mEXEAddress)
	{
		MultilevelPointerSpecialisation::ExeOffset::mEXEAddress = GetModuleHandleA(NULL);// null means get the handle for the currently running process
		if (!MultilevelPointerSpecialisation::ExeOffset::mEXEAddress) 
		{ 
			*SetLastErrorByRef() << "Couldn't get MCC exe process handle" << std::endl;
			return false;
		}
	}
	return dereferencePointer(ExeOffset::mEXEAddress, this->mOffsets, resolvedOut);
}

bool MultilevelPointerSpecialisation::BaseOffset::resolve(uintptr_t* resolvedOut) const
{
	return dereferencePointer(this->mBaseAddress, this->mOffsets, resolvedOut);
}

bool MultilevelPointerSpecialisation::ModuleOffset::resolve(uintptr_t* resolvedOut) const
{
	auto moduleAddress = ModuleCache::getModuleHandle(this->mModuleName);
	if (!moduleAddress.has_value()) 
	{
		*SetLastErrorByRef() << "ModuleOffset resolution failed, modulecache did not contain this MLP's module: " << wstr_to_str(this->mModuleName) << std::endl;
		return false;
	}


	return dereferencePointer(moduleAddress.value(), this->mOffsets, resolvedOut);
}

bool MultilevelPointerSpecialisation::Resolved::resolve(uintptr_t* resolvedOut) const
{
	if (IsBadReadPtr(this->mBaseAddress, (size_t)8))
	{
		*SetLastErrorByRef() << "Resolved resolution failed, bad read pointer: " << this->mBaseAddress << std::endl;
		return false;
	}
	*resolvedOut = (uintptr_t)this->mBaseAddress;
	return true;
}




void MultilevelPointerSpecialisation::BaseOffset::updateBaseAddress(void* const& baseAddress)
{
	this->mBaseAddress = baseAddress;
}


namespace
{
	constexpr size_t          tebThreadLocalStoragePointerOffset = 0x58;
	constexpr THREADINFOCLASS threadBasicInformationClass        = (THREADINFOCLASS)0;
	constexpr auto            threadRescanInterval               = std::chrono::milliseconds(250);

	struct ThreadBasicInformation
	{
		NTSTATUS exitStatus;
		PVOID tebBaseAddress;
		CLIENT_ID clientId;
		ULONG_PTR affinityMask;
		LONG priority;
		LONG basePriority;
	};

	using NtQueryInformationThreadFn = NTSTATUS(NTAPI*)(HANDLE, THREADINFOCLASS, PVOID, ULONG, PULONG);

	std::optional<uint32_t> readModuleTlsIndex(HMODULE module)
	{
		auto moduleBase = (uintptr_t)module;
		auto dosHeader = (const IMAGE_DOS_HEADER*)moduleBase;
		auto ntHeaders = (const IMAGE_NT_HEADERS64*)(moduleBase + dosHeader->e_lfanew);
		const auto& tlsDirectoryEntry = ntHeaders->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
		if (tlsDirectoryEntry.VirtualAddress == 0)
		{
			return std::nullopt;
		}
		auto tlsDirectory = (const IMAGE_TLS_DIRECTORY64*)(moduleBase + tlsDirectoryEntry.VirtualAddress);
		if (tlsDirectory->AddressOfIndex == 0 || IsBadReadPtr((void*)tlsDirectory->AddressOfIndex, sizeof(uint32_t)))
		{
			return std::nullopt;
		}
		return *(const uint32_t*)tlsDirectory->AddressOfIndex;
	}

	std::vector<uintptr_t> getThreadTlsArraysOfCurrentProcess()
	{
		std::vector<uintptr_t> result;
		static auto ntQueryInformationThread = (NtQueryInformationThreadFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
		if (!ntQueryInformationThread)
		{
			return result;
		}

		HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
		if (snapshot == INVALID_HANDLE_VALUE)
		{
			return result;
		}

		const DWORD currentProcessId = GetCurrentProcessId();
		THREADENTRY32 threadEntry{ .dwSize = sizeof(THREADENTRY32) };
		for (BOOL hasEntry = Thread32First(snapshot, &threadEntry); hasEntry; hasEntry = Thread32Next(snapshot, &threadEntry))
		{
			if (threadEntry.th32OwnerProcessID != currentProcessId)
			{
				continue;
			}

			HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, threadEntry.th32ThreadID);
			if (!thread)
			{
				continue;
			}

			ThreadBasicInformation basicInformation{};
			if (NT_SUCCESS(ntQueryInformationThread(thread, threadBasicInformationClass, &basicInformation, sizeof(basicInformation), nullptr))
				&& basicInformation.tebBaseAddress)
			{
				auto tlsArrayAddress = (uintptr_t)basicInformation.tebBaseAddress + tebThreadLocalStoragePointerOffset;
				if (!IsBadReadPtr((void*)tlsArrayAddress, sizeof(uintptr_t)) && *(uintptr_t*)tlsArrayAddress)
				{
					result.push_back(*(uintptr_t*)tlsArrayAddress); /**/PLOG_INFO << "DEBUG-TLS scan tid " << threadEntry.th32ThreadID << " tlsArray " << std::hex << *(uintptr_t*)tlsArrayAddress << std::dec;
				}
			}
			CloseHandle(thread);
		}
		CloseHandle(snapshot);
		return result;
	}
}

bool MultilevelPointerSpecialisation::ModuleTlsOffset::resolveOnThread(uintptr_t threadTlsArray, uint32_t tlsIndex, uintptr_t* resolvedOut) const
{
	auto moduleTlsBlockAddress = threadTlsArray + (uintptr_t)tlsIndex * sizeof(uintptr_t);
	if (IsBadReadPtr((void*)moduleTlsBlockAddress, sizeof(uintptr_t)))
	{
		return false;
	}
	auto moduleTlsBlock = *(void**)moduleTlsBlockAddress;
	if (!moduleTlsBlock)
	{
		return false;
	}
	return dereferencePointer(moduleTlsBlock, this->mOffsets, resolvedOut);
}

uintptr_t MultilevelPointerSpecialisation::ModuleTlsOffset::findThreadTlsArrayThatResolves(uint32_t tlsIndex) const
{
	uintptr_t unused;
	for (auto threadTlsArray : getThreadTlsArraysOfCurrentProcess())
	{
		if (resolveOnThread(threadTlsArray, tlsIndex, &unused))
		{
			/**/PLOG_INFO << "DEBUG-TLS picked tlsArray " << std::hex << threadTlsArray << " resolves to " << unused << " value " << (IsBadReadPtr((void*)unused, sizeof(uint32_t)) ? std::string("unreadable") : std::format("{:08X}", *(uint32_t*)unused)) << std::dec; return threadTlsArray;
		}
	}
	return 0;
}

bool MultilevelPointerSpecialisation::ModuleTlsOffset::resolveOnCurrentThread(uintptr_t* resolvedOut) const
{
	auto moduleAddress = ModuleCache::getModuleHandle(this->mModuleName);
	if (!moduleAddress.has_value())
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, modulecache did not contain this MLP's module: " << wstr_to_str(this->mModuleName) << std::endl;
		return false;
	}

	auto tlsIndex = readModuleTlsIndex(moduleAddress.value());
	if (!tlsIndex.has_value())
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, module has no TLS index: " << wstr_to_str(this->mModuleName) << std::endl;
		return false;
	}

	auto currentThreadTlsArray = (uintptr_t)__readgsqword(tebThreadLocalStoragePointerOffset);
	if (!resolveOnThread(currentThreadTlsArray, tlsIndex.value(), resolvedOut))
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, the current thread does not have this chain populated" << std::endl;
		return false;
	}
	return true;
}

bool MultilevelPointerSpecialisation::ModuleTlsOffset::resolve(uintptr_t* resolvedOut) const
{
	auto moduleAddress = ModuleCache::getModuleHandle(this->mModuleName);
	if (!moduleAddress.has_value())
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, modulecache did not contain this MLP's module: " << wstr_to_str(this->mModuleName) << std::endl;
		return false;
	}

	auto tlsIndex = readModuleTlsIndex(moduleAddress.value());
	if (!tlsIndex.has_value())
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, module has no TLS index: " << wstr_to_str(this->mModuleName) << std::endl;
		return false;
	}

	std::scoped_lock lock(mCacheMutex);
	if (mCachedThreadTlsArray && resolveOnThread(mCachedThreadTlsArray, tlsIndex.value(), resolvedOut) && /**/[&] { if (!IsBadReadPtr((void*)*resolvedOut, 4) && *(uint32_t*)*resolvedOut == 0) { PLOG_INFO << "DEBUG-TLS cached zero at " << std::hex << *resolvedOut << " cachedArray " << mCachedThreadTlsArray << std::dec; } return true; }())
	{
		return true;
	}
	/**/PLOG_INFO << "DEBUG-TLS cache dropped, was " << std::hex << mCachedThreadTlsArray << std::dec; mCachedThreadTlsArray = 0;

	// Enumerating threads costs milliseconds and this runs per frame, so a failed lookup (eg main menu, loading) is retried at a limited rate.
	auto now = std::chrono::steady_clock::now();
	if (now - mLastThreadScan < threadRescanInterval)
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, no game thread has this chain populated yet" << std::endl;
		return false;
	}
	mLastThreadScan = now;

	mCachedThreadTlsArray = findThreadTlsArrayThatResolves(tlsIndex.value());
	if (!mCachedThreadTlsArray)
	{
		*SetLastErrorByRef() << "ModuleTlsOffset resolution failed, no game thread has this chain populated" << std::endl;
		return false;
	}
	return resolveOnThread(mCachedThreadTlsArray, tlsIndex.value(), resolvedOut);
}


// special readData variation for strings, to handle MCC's short-string-optimization
bool MultilevelPointer::readMCCString(std::string& resolvedOut) const
{



	uintptr_t pString;
	if (!this->resolve(&pString)) return false;

	LOG_ONCE_CAPTURE(PLOG_VERBOSE << "readMCCString parsing @" << std::hex << p, p = pString);

	uint64_t strLength = *(uint64_t*)(((uintptr_t)pString) + 0x10); // int value of string length is stored at +0x10 from string start
	uint64_t strCapacity = *(uint64_t*)(((uintptr_t)pString) + 0x18); // int value of string length is stored at +0x10 from string start

	LOG_ONCE_CAPTURE(PLOG_VERBOSE << "readString parsing strLength @" << std::hex << (((uintptr_t)p) + 0x10), p = pString);
	LOG_ONCE_CAPTURE(PLOG_VERBOSE << "readString parsing strCapacity @" << std::hex << (((uintptr_t)p) + 0x18), p = pString);

	// Validity checks
	if (strLength == 0) // empty string or invalid pointer
	{
		*SetLastErrorByRef() << "readString failed, strLength was zero : " << std::hex << strLength << std::endl;
		return false;
	}

	if (strCapacity < 0x0F) // Capacity will always be atleast 0x0F (size of short-string buffer)
	{
		*SetLastErrorByRef() << "readString failed, strCapacity was less than 0x10 : " << std::hex << strCapacity << std::endl;
		return false;
	}

	if (strLength > strCapacity) // Capacity will always bigger or equal to Length
	{
		*SetLastErrorByRef() << "readString failed, strCapacity was less than strLength : " << std::hex << strLength << " : " << strCapacity << std::endl;
		return false;
	}

	strLength += 1; // Add one to our strLength so we can get the null termination character too

	auto potentialChars = std::make_unique<char[]>(strLength); // + 1 so we get the null termination character too

	// Handle shortstring vs longstring
	if (strLength <= 0x10)
	{
		LOG_ONCE(PLOG_VERBOSE << "short string case");
		//short string case - the string is stored in the buffer
		std::memcpy(potentialChars.get(), (void*)pString, strLength); // our void* is actually the char*, so we can copy that

	}
	else
	{
		LOG_ONCE(PLOG_VERBOSE << "long string case");
		//long string case. follow the pointer in the buffer to the real char* (ie we're dealing with a char**)
		std::memcpy(potentialChars.get(), *(void**)pString, strLength);
	}

	// Confirm that our string is valid
	// The string should contain a null termination char at the END, and ONLY at the end
	for (int i = 0; i < strLength; i++)
	{
		// if not the last char in the string
		if (i != strLength - 1)
		{
			// failure if it's a null char
			if (potentialChars.get()[i] == '\0')
			{
				*SetLastErrorByRef() << "readString failed, null termination character found before end of string" << std::endl;
				return false;
			}
		}
		else // we're at end of string
		{
			// failure if it's NOT a null char
			if (potentialChars.get()[i] != '\0')
			{
				*SetLastErrorByRef() << "readString failed, null termination character not found at end of string" << std::endl;
				return false;
			}
		}
	}

	// copy chars to a string
	resolvedOut = std::string(potentialChars.get());

	return true;



}

// special readData variation for strings
bool MultilevelPointer::readString(std::string& resolvedOut) const
{
	uintptr_t pString;
	if (!this->resolve(&pString)) return false;

	LOG_ONCE_CAPTURE(PLOG_VERBOSE << "readString parsing @" << std::hex << p, p = pString);

	// copy chars to a string
	char* pChars = (char*)pString;
	char buffer[255];

	for (int i = 0; i < 255; i++)
	{
		buffer[i] = *pChars;
		pChars++;
		if (buffer[i] == '\n') break;
	}

	resolvedOut = buffer;
	return resolvedOut.size() != 255;

}

// special readData variation for wstrings
bool MultilevelPointer::readWString(std::wstring& resolvedOut) const
{
	uintptr_t pString;
	if (!this->resolve(&pString)) return false;

	LOG_ONCE_CAPTURE(PLOG_VERBOSE << "readWString parsing @" << std::hex << p, p = pString);

	// copy chars to a string
	WCHAR* pChars = (WCHAR*)pString;
	WCHAR buffer[255];

	for (int i = 0; i < 255; i++)
	{
		buffer[i] = *pChars;
		pChars++;
		if (buffer[i] == L'\n') break;
	}

	resolvedOut = buffer;
	return resolvedOut.size() != 255;
}
