/*

Copyright (c) 2017 Shorthorn Project

Module Name:

    process.c

Abstract:

    This module implements Win32 Thread Object APIs

Author:

    Skulltrail 18-March-2017

Revision History:

--*/

#include <main.h>

WINE_DEFAULT_DEBUG_CHANNEL(process); 

#define PF_SSSE3_INSTRUCTIONS_AVAILABLE 36
#define PF_SSE4_1_INSTRUCTIONS_AVAILABLE 37
#define PF_SSE4_2_INSTRUCTIONS_AVAILABLE 38
#define PF_AVX_INSTRUCTIONS_AVAILABLE 39
#define PF_AVX2_INSTRUCTIONS_AVAILABLE 40
#define PF_AVX512F_INSTRUCTIONS_AVAILABLE 41
#define LTP_PC_SMT 0x1
#define QUOTA_LIMITS_HARDWS_MIN_ENABLE 0x00000001
#define QUOTA_LIMITS_HARDWS_MAX_ENABLE 0x00000004

UNICODE_STRING NoDefaultCurrentDirectoryInExePath = RTL_CONSTANT_STRING(L"NoDefaultCurrentDirectoryInExePath");

static const WCHAR nosandboxW[] = {' ','-','-','n','o','-','s','a','n','d','b','o','x',0};

typedef BOOL (WINAPI *PFN_CreateProcessInternalW)(
    HANDLE hUserToken,
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation,
    PHANDLE hNewToken
);

/* Typedefs */
typedef BOOL (WINAPI *PFN_CreateProcessA)(
    LPCSTR lpApplicationName,
    LPSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCSTR lpCurrentDirectory,
    LPSTARTUPINFOA lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation
);

typedef BOOL (WINAPI *PFN_CreateProcessW)(
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation
);

typedef BOOL (WINAPI *PFN_CreateProcessInternalA)(
    HANDLE hUserToken,
    LPCSTR lpApplicationName,
    LPSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCSTR lpCurrentDirectory,
    LPSTARTUPINFOA lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation,
    PHANDLE hNewToken
);

/* Ponteiro para a função original */
static PFN_CreateProcessInternalW CreateProcessInternalWNative = NULL;
static PFN_CreateProcessA CreateProcessANative = NULL;
static PFN_CreateProcessW CreateProcessWNative = NULL;

typedef struct _PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY {
  union {
    DWORD Flags;
    struct {
      DWORD DisallowWin32kSystemCalls : 1;
      DWORD AuditDisallowWin32kSystemCalls : 1;
      DWORD DisallowFsctlSystemCalls : 1;
      DWORD AuditDisallowFsctlSystemCalls : 1;
      DWORD ReservedFlags : 28;
    } DUMMYSTRUCTNAME;
  } DUMMYUNIONNAME;
} PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY, *PPROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY;

PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY globalPolicy;

typedef struct _SYSTEM_LOGICAL_INFORMATION_FILLED{
	CACHE_DESCRIPTOR  CacheLevel1;
	CACHE_DESCRIPTOR  CacheLevel2;
	CACHE_DESCRIPTOR  CacheLevel3;
	DWORD PackagesNumber;
	DWORD CoresNumber;
	DWORD LogicalProcessorsNumber;
	DWORD NumaNumber;
}SYSTEM_LOGICAL_INFORMATION_FILLED, *PSYSTEM_LOGICAL_INFORMATION_FILLED;

typedef BOOL (WINAPI *LPFN_GLPI)(
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION, 
    PDWORD);

DWORD 
WINAPI 
GetProcessImageFileNameW(
  _In_  HANDLE hProcess,
  _Out_ LPWSTR lpImageFileName,
  _In_  DWORD  nSize
);

DWORD 
WINAPI 
GetProcessImageFileNameA(
  _In_  HANDLE hProcess,
  _Out_ LPTSTR lpImageFileName,
  _In_  DWORD  nSize
);

/******************************************************************
 *		QueryFullProcessImageNameW (KERNEL32.@)
 */
/******************************************************************
 *         QueryFullProcessImageNameW   (kernelex.@)
 */
BOOL WINAPI DECLSPEC_HOTPATCH QueryFullProcessImageNameW( HANDLE process, DWORD flags,
                                                          WCHAR *name, DWORD *size )
{
    BYTE buffer[sizeof(UNICODE_STRING) + MAX_PATH*sizeof(WCHAR)];  /* this buffer should be enough */
    UNICODE_STRING *dynamic_buffer = NULL;
    UNICODE_STRING *result = NULL;
    NTSTATUS status;
    DWORD needed;

    /* FIXME: Use ProcessImageFileName for the PROCESS_NAME_NATIVE case */
    status = NtQueryInformationProcess( process, ProcessImageFileName, buffer,
                                        sizeof(buffer) - sizeof(WCHAR), &needed );
    if (status == STATUS_INFO_LENGTH_MISMATCH)
    {
        dynamic_buffer = HeapAlloc( GetProcessHeap(), 0, needed + sizeof(WCHAR) );
        status = NtQueryInformationProcess( process, ProcessImageFileName, dynamic_buffer,
                                            needed, &needed );
        result = dynamic_buffer;
    }
    else
        result = (UNICODE_STRING *)buffer;

    if (status) goto cleanup;

    if (flags & PROCESS_NAME_NATIVE && result->Length > 2 * sizeof(WCHAR))
    {
        WCHAR drive[3];
        WCHAR device[1024];
        DWORD ntlen, devlen;

        if (result->Buffer[1] != ':' || result->Buffer[0] < 'A' || result->Buffer[0] > 'Z')
        {
            /* We cannot convert it to an NT device path so fail */
            status = STATUS_NO_SUCH_DEVICE;
            goto cleanup;
        }

        /* Find this drive's NT device path */
        drive[0] = result->Buffer[0];
        drive[1] = ':';
        drive[2] = 0;
        if (!QueryDosDeviceW(drive, device, ARRAY_SIZE(device)))
        {
            status = STATUS_NO_SUCH_DEVICE;
            goto cleanup;
        }

        devlen = lstrlenW(device);
        ntlen = devlen + (result->Length/sizeof(WCHAR) - 2);
        if (ntlen + 1 > *size)
        {
            status = STATUS_BUFFER_TOO_SMALL;
            goto cleanup;
        }
        *size = ntlen;

        memcpy( name, device, devlen * sizeof(*device) );
        memcpy( name + devlen, result->Buffer + 2, result->Length - 2 * sizeof(WCHAR) );
        name[*size] = 0;
        TRACE( "NT path: %s\n", debugstr_w(name) );
    }
    else
    {
        if (result->Length/sizeof(WCHAR) + 1 > *size)
        {
            status = STATUS_BUFFER_TOO_SMALL;
            goto cleanup;
        }

        *size = result->Length/sizeof(WCHAR);
        memcpy( name, result->Buffer, result->Length );
        name[*size] = 0;
    }

cleanup:
    HeapFree( GetProcessHeap(), 0, dynamic_buffer );
    return set_ntstatus( status );
}

/******************************************************************
 *         QueryFullProcessImageNameA   (kernelex.@)
 */
BOOL WINAPI DECLSPEC_HOTPATCH QueryFullProcessImageNameA( HANDLE process, DWORD flags,
                                                          char *name, DWORD *size )
{
    BOOL ret;
    DWORD sizeW = *size;
    WCHAR *nameW = HeapAlloc( GetProcessHeap(), 0, *size * sizeof(WCHAR) );

    ret = QueryFullProcessImageNameW( process, flags, nameW, &sizeW );
    if (ret) ret = (WideCharToMultiByte( CP_ACP, 0, nameW, -1, name, *size, NULL, NULL) > 0);
    if (ret) *size = strlen( name );
    HeapFree( GetProcessHeap(), 0, nameW );
    return ret;
}

BOOL
WINAPI
BasepIsCurDirAllowedForPlainExeNames(VOID)
{
    NTSTATUS Status;
    UNICODE_STRING EmptyString;

    RtlInitEmptyUnicodeString(&EmptyString, NULL, 0);
    Status = RtlQueryEnvironmentVariable_U(NULL,
                                           &NoDefaultCurrentDirectoryInExePath,
                                           &EmptyString);
    return !NT_SUCCESS(Status) && Status != STATUS_BUFFER_TOO_SMALL;
}

/*
 * @implemented
 */
BOOL
WINAPI
NeedCurrentDirectoryForExePathW(IN LPCWSTR ExeName)
{
    if (wcschr(ExeName, L'\\')) return TRUE;

    return BasepIsCurDirAllowedForPlainExeNames();
}

/*
 * @implemented
 */
BOOL
WINAPI
NeedCurrentDirectoryForExePathA(IN LPCSTR ExeName)
{
    if (strchr(ExeName, '\\')) return TRUE;

    return BasepIsCurDirAllowedForPlainExeNames();
}

BOOL
WINAPI
SetEnvironmentStringsA(
    LPSTR NewEnvironment
)
{
    PSTR           Temp;
    OEM_STRING     Buffer;
    UNICODE_STRING Unicode;
    SIZE_T         Len;
    NTSTATUS       Status;

    Temp = NewEnvironment;
 
    while (1) {
        Len = strlen (Temp);
        if (Len == 0 || strchr (Temp+1, '=') == NULL) {
            BaseSetLastNTError (STATUS_INVALID_PARAMETER);
            return FALSE;
        }
        Temp += Len + 1;
        if (*Temp == '\0') {
            Temp++;
            break;
        }
    }

    //
    // Calculate total size of buffer needed to hold the block
    //

    Len = Temp - NewEnvironment;

    if (Len > UNICODE_STRING_MAX_CHARS) {
        BaseSetLastNTError (STATUS_INVALID_PARAMETER);
        return FALSE;
    }

    Buffer.Length = (USHORT) Len;
    Buffer.Buffer = NewEnvironment;


    Status = RtlOemStringToUnicodeString (&Unicode, &Buffer, TRUE);
    if (!NT_SUCCESS (Status)) {
        BaseSetLastNTError (STATUS_INVALID_PARAMETER);
        return FALSE;
    }
    Status = RtlSetEnvironmentStrings (Unicode.Buffer, Unicode.Length);

    RtlFreeUnicodeString (&Unicode);

    if (!NT_SUCCESS (Status)) {
        BaseSetLastNTError (STATUS_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

BOOL
WINAPI
SetEnvironmentStringsW(
    LPWSTR NewEnvironment
)
{
    SIZE_T   Len;
    PWSTR    Temp, p;
    NTSTATUS Status;

    Temp = NewEnvironment;
 
    while (1) {
        Len = wcslen (Temp);

        //
        // Reject zero length strings
        //
        if (Len == 0) {
            BaseSetLastNTError (STATUS_INVALID_PARAMETER);
            return FALSE;
        }

        //
        // Reject strings without '=' in the name or if the first part of the string is too big.
        //
        p = wcschr (Temp+1, '=');
        if (p == NULL || (p - Temp) > UNICODE_STRING_MAX_CHARS || Len - (p - Temp) - 1 > UNICODE_STRING_MAX_CHARS) {
            BaseSetLastNTError (STATUS_INVALID_PARAMETER);
            return FALSE;
        }
        Temp += Len + 1;
        if (*Temp == L'\0') {
            Temp++;
            break;
        }
    }

    //
    // Calculate total size of buffer needed to hold the block
    //

    Len = (PUCHAR)Temp - (PUCHAR)NewEnvironment;

    Status = RtlSetEnvironmentStrings (NewEnvironment, Len);
    if (!NT_SUCCESS (Status)) {
        BaseSetLastNTError (STATUS_INVALID_PARAMETER);
        return FALSE;
    }
    return TRUE;
}

BOOL
WINAPI
SetProcessWorkingSetSizeEx(
    HANDLE hProcess,
    SIZE_T dwMinimumWorkingSetSize,
    SIZE_T dwMaximumWorkingSetSize,
    ULONG  Flags
    )
{
    QUOTA_LIMITS_EX QuotaLimits={0};
    NTSTATUS Status;
    BOOL rv;

    if (dwMinimumWorkingSetSize == 0 || dwMaximumWorkingSetSize == 0) {
        Status = STATUS_INVALID_PARAMETER;
        rv = FALSE;
    } else {

        QuotaLimits.MaximumWorkingSetSize = dwMaximumWorkingSetSize;
        QuotaLimits.MinimumWorkingSetSize = dwMinimumWorkingSetSize;
        QuotaLimits.Flags = Flags;
		
        Status = NtSetInformationProcess (hProcess,
                                          ProcessQuotaLimits,
                                          &QuotaLimits,
                                          sizeof(QuotaLimits));
		
		if (Status == STATUS_INFO_LENGTH_MISMATCH) { // XP
			return SetProcessWorkingSetSize(hProcess, dwMinimumWorkingSetSize, dwMaximumWorkingSetSize);
		}else if (!NT_SUCCESS (Status)) {
            rv = FALSE;
        } else {
            rv = TRUE;
        }
    }

    if (!rv) {
        BaseSetLastNTError (Status);
    }
    return rv;
}

/*
 * @implemented
 */
BOOL
WINAPI
GetProcessWorkingSetSizeEx(
	IN HANDLE hProcess,
	OUT PSIZE_T lpMinimumWorkingSetSize,
	OUT PSIZE_T lpMaximumWorkingSetSize,
	OUT PDWORD Flags
)
{
    QUOTA_LIMITS_EX QuotaLimits;
    NTSTATUS Status;

    /* Query the kernel about this */
    Status = NtQueryInformationProcess(hProcess,
                                       ProcessQuotaLimits,
                                       &QuotaLimits,
                                       sizeof(QuotaLimits),
                                       NULL);
    if (!NT_SUCCESS(Status))
    {
		
		if (Status == STATUS_INFO_LENGTH_MISMATCH) { // XP
			if (!GetProcessWorkingSetSize(hProcess, lpMinimumWorkingSetSize, lpMaximumWorkingSetSize))
				return FALSE;
			
			/* The only flag that applies to XP is HARDWS_ENABLE */
			*Flags = QUOTA_LIMITS_HARDWS_MIN_ENABLE | QUOTA_LIMITS_HARDWS_MAX_ENABLE;
			return TRUE;
		}
		
        /* Return error */
        BaseSetLastNTError(Status);
        return FALSE;
    }

    /* Copy the quota information out */
    *lpMinimumWorkingSetSize = QuotaLimits.MinimumWorkingSetSize;
    *lpMaximumWorkingSetSize = QuotaLimits.MaximumWorkingSetSize;
    *Flags = QuotaLimits.Flags;
    return TRUE;
}

/*
 * @implemented
 */
BOOL
WINAPI
GetLogicalProcessorInformation(
	OUT PSYSTEM_LOGICAL_PROCESSOR_INFORMATION Buffer,
    IN OUT PDWORD ReturnLength
)
{
    NTSTATUS Status;
	LPFN_GLPI glpi;
	
    glpi = (LPFN_GLPI) GetProcAddress(
                            GetModuleHandle(TEXT("kernel32")),
                            "GetLogicalProcessorInformation");
    if (NULL == glpi) 
    {
		Status = NtQuerySystemInformation(SystemLogicalProcessorInformation,
										  Buffer,
										  *ReturnLength,
										  ReturnLength);

		/* Normalize the error to what Win32 expects */
		if (Status == STATUS_INFO_LENGTH_MISMATCH) Status = STATUS_BUFFER_TOO_SMALL;
		if (!NT_SUCCESS(Status))
		{
			BaseSetLastNTError(Status);
			return FALSE;
		}

		return TRUE;
    }else{
		return (BOOL)glpi(Buffer, ReturnLength);
	}

    if (!ReturnLength)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
}

 /**********************************************************************
*           FlushProcessWriteBuffers     (KERNEL32.@)
*/
VOID 
WINAPI 
FlushProcessWriteBuffers(void)
{
    static int once = 0;
 
    if (!once++)
         DbgPrint("FlushProcessWriteBuffers is stub\n");
}

static DWORD log_proc_ex_size_plus(DWORD size)
{
    /* add SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX.Relationship and .Size */
    return sizeof(LOGICAL_PROCESSOR_RELATIONSHIP) + sizeof(DWORD) + size;
}

size_t BitCountTable[256] =
{
	0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4,
	1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
	1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
	1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
	2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6,
	3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
	3, 4, 4, 5, 4, 5, 5, 6, 4, 5, 5, 6, 5, 6, 6, 7,
	4, 5, 5, 6, 5, 6, 6, 7, 5, 6, 6, 7, 6, 7, 7, 8
};

//#ifdef _X86_ //Using wine implementation for x86, work fine with cpu-z, chromium, etc
//Helper function to count set bits in the processor mask.
DWORD CountSetBits(ULONG_PTR bitMask)
{
    DWORD LSHIFT = sizeof(ULONG_PTR)*8 - 1;
    DWORD bitSetCount = 0;
    ULONG_PTR bitTest = (ULONG_PTR)1 << LSHIFT;    
    DWORD i;
    
    for (i = 0; i <= LSHIFT; ++i)
    {
        bitSetCount += ((bitMask & bitTest)?1:0);
        bitTest/=2;
    }

    return bitSetCount;
}

static BOOL grow_logical_proc_buf(SYSTEM_LOGICAL_PROCESSOR_INFORMATION **pdata,
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **pdataex, DWORD *max_len)
{
    if (pdata)
    {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION *new_data;

        *max_len *= 2;
        new_data = RtlReAllocateHeap(NtCurrentTeb()->ProcessEnvironmentBlock->ProcessHeap, 0, *pdata, *max_len*sizeof(*new_data));
        if (!new_data)
            return FALSE;

        *pdata = new_data;
    }
    else
    {
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *new_dataex;

        *max_len *= 2;
        new_dataex = RtlReAllocateHeap(NtCurrentTeb()->ProcessEnvironmentBlock->ProcessHeap, HEAP_ZERO_MEMORY, *pdataex, *max_len*sizeof(*new_dataex));
        if (!new_dataex)
            return FALSE;

        *pdataex = new_dataex;
    }

    return TRUE;
}
 
static inline BOOL logical_proc_info_add_by_id(
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **pdataex, 
	DWORD *len, 
	DWORD *pmax_len,
    LOGICAL_PROCESSOR_RELATIONSHIP rel, 
	DWORD id, 
	ULONG_PTR mask,
	DWORD flags
)
{
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *dataex;
        DWORD ofs = 0;

        while(ofs < *len)
        {
            dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + ofs);
            if (rel == RelationProcessorPackage && dataex->Relationship == rel && dataex->Processor.Reserved[1] == id)
            {
                dataex->Processor.GroupMask[0].Mask |= mask;
                return TRUE;
            }
            ofs += dataex->Size;
        }

        /* TODO: For now, just one group. If more than 64 processors, then we
         * need another group. */

        while (ofs + log_proc_ex_size_plus(sizeof(PROCESSOR_RELATIONSHIP)) > *pmax_len)
        {
            if (!grow_logical_proc_buf(NULL, pdataex, pmax_len))
                return FALSE;
        }

        dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + ofs);

        dataex->Relationship = rel;
        dataex->Size = log_proc_ex_size_plus(sizeof(PROCESSOR_RELATIONSHIP));
		dataex->Processor.Flags = flags;
		dataex->Processor.EfficiencyClass = 0;
		dataex->Processor.GroupCount = 1;
		dataex->Processor.GroupMask->Group = 0;
		dataex->Processor.GroupMask->Mask = mask;		
        // /* mark for future lookup */
        // dataex->Processor.Reserved[0] = 0;
        // dataex->Processor.Reserved[1] = id;

        *len += dataex->Size;
    return TRUE;
}

static inline BOOL logical_proc_info_add_cache(
	SYSTEM_LOGICAL_PROCESSOR_INFORMATION **pdata,
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **pdataex, 
	DWORD *len,
    DWORD *pmax_len, 
	ULONG_PTR mask, 
	CACHE_DESCRIPTOR *cache
)
{
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *dataex;
        DWORD ofs;

        for (ofs = 0; ofs < *len; )
        {
            dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + ofs);
            if (dataex->Relationship == RelationCache && dataex->Cache.GroupMask.Mask == mask &&
                    dataex->Cache.Level == cache->Level && dataex->Cache.Type == cache->Type)
                return TRUE;
            ofs += dataex->Size;
        }

        while (ofs + log_proc_ex_size_plus(sizeof(CACHE_RELATIONSHIP)) > *pmax_len)
        {
            if (!grow_logical_proc_buf(NULL, pdataex, pmax_len))
                return FALSE;
        }

        dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + ofs);

        dataex->Relationship = RelationCache;
        dataex->Size = log_proc_ex_size_plus(sizeof(CACHE_RELATIONSHIP));
        dataex->Cache.Level = cache->Level;
        dataex->Cache.Associativity = cache->Associativity;
        dataex->Cache.LineSize = cache->LineSize;
        dataex->Cache.CacheSize = cache->Size;
        dataex->Cache.Type = cache->Type;
        dataex->Cache.GroupMask.Mask = mask;
        dataex->Cache.GroupMask.Group = 0;

        *len += dataex->Size;
    return TRUE;
}

static inline BOOL logical_proc_info_add_numa_node(
	SYSTEM_LOGICAL_PROCESSOR_INFORMATION **pdata,
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **pdataex, 
	DWORD *len, 
	DWORD *pmax_len, 
	ULONG_PTR mask,
    DWORD node_id
)
{
        SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *dataex;

        while (*len + log_proc_ex_size_plus(sizeof(NUMA_NODE_RELATIONSHIP)) > *pmax_len)
        {
            if (!grow_logical_proc_buf(NULL, pdataex, pmax_len))
                return FALSE;
        }

        dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + *len);

        dataex->Relationship = RelationNumaNode;
        dataex->Size = log_proc_ex_size_plus(sizeof(NUMA_NODE_RELATIONSHIP));
        dataex->NumaNode.NodeNumber = node_id;
        dataex->NumaNode.GroupMask.Mask = mask;
        dataex->NumaNode.GroupMask.Group = 0;

        *len += dataex->Size;
    return TRUE;
}

static inline BOOL logical_proc_info_add_group(
	SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **pdataex,
    DWORD *len, 
	DWORD *pmax_len, 
	DWORD num_cpus, 
	ULONG_PTR mask
)
{
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *dataex;

    while (*len + log_proc_ex_size_plus(sizeof(GROUP_RELATIONSHIP)) > *pmax_len)
    {
        if (!grow_logical_proc_buf(NULL, pdataex, pmax_len))
            return FALSE;
    }

    dataex = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(((char *)*pdataex) + *len);

    dataex->Relationship = RelationGroup;
    dataex->Size = log_proc_ex_size_plus(sizeof(GROUP_RELATIONSHIP));
    dataex->Group.MaximumGroupCount = 1;
    dataex->Group.ActiveGroupCount = 1;
    dataex->Group.GroupInfo->MaximumProcessorCount = num_cpus;
    dataex->Group.GroupInfo->ActiveProcessorCount = num_cpus;
    dataex->Group.GroupInfo->ActiveProcessorMask = mask;

    *len += dataex->Size;

    return TRUE;
}

/* for 'data', max_len is the array count. for 'dataex', max_len is in bytes */
static NTSTATUS create_logical_proc_info(
   LOGICAL_PROCESSOR_RELATIONSHIP relationship,
   SYSTEM_LOGICAL_PROCESSOR_INFORMATION **data,
   SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX **dataex, 
   DWORD *max_len)
{
    //DWORD pkgs_no;
	//DWORD cores_no;
	DWORD lcpu_no;
	//DWORD lcpu_per_core; 
	//DWORD cores_per_package; 
	DWORD len = 0;
	
    //DWORD cache_ctrs[10] = {0};
    ULONG_PTR all_cpus_mask = 0;
    //CACHE_DESCRIPTOR cache[10];
    //LONGLONG cache_sharing[10];
    //DWORD p;//,i,j,k;
    BOOL done = FALSE;
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION buffer = NULL;
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION ptr = NULL;
    DWORD returnLength = 0;
    DWORD logicalProcessorCount = 0;
    DWORD numaNodeCount = 0;
    DWORD processorCoreCount = 0;
    DWORD processorL1CacheCount = 0;
    DWORD processorL2CacheCount = 0;
    DWORD processorL3CacheCount = 0;
    DWORD processorPackageCount = 1;
    DWORD byteOffset = 0;
    PCACHE_DESCRIPTOR currentCache;
    CACHE_DESCRIPTOR cacheLevel1;
    CACHE_DESCRIPTOR cacheLevel2;
    CACHE_DESCRIPTOR cacheLevel3;
	SYSTEM_INFO SysInfo;
	DWORD_PTR ActiveProcessorMask;
	
	GetSystemInfo(&SysInfo);
	
	ActiveProcessorMask = SysInfo.dwActiveProcessorMask;	

    while (!done)
    {
        DWORD rc = GetLogicalProcessorInformation(buffer, &returnLength);

        if (FALSE == rc) 
        {
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) 
            {
                if (buffer) 
                    RtlFreeHeap(GetProcessHeap(),0,buffer);

                buffer = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION)RtlAllocateHeap(GetProcessHeap(), HEAP_ZERO_MEMORY, returnLength);

                if (NULL == buffer) 
                {
                    DbgPrint(TEXT("\nError: Allocation failure\n"));
                    return STATUS_NO_MEMORY;
                }
            } 
            else 
            {
                DbgPrint(TEXT("\nError %d\n"), GetLastError());
                return STATUS_NO_MEMORY;
            }
        } 
        else
        {
            done = TRUE;
        }
    }

    ptr = buffer;
	
	if(relationship == RelationNumaNode || relationship == RelationProcessorCore || relationship == RelationCache || relationship == RelationProcessorPackage || relationship == RelationAll)
	{

		while (byteOffset + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION) <= returnLength) 
		{
			if (relationship == RelationAll || ptr->Relationship == relationship){
				switch (ptr->Relationship) 
				{
					case RelationNumaNode:
						// Non-NUMA systems report a single record of this type.
						numaNodeCount++;
						if(!logical_proc_info_add_numa_node(data, dataex, &len, max_len, ActiveProcessorMask, 0))
							return STATUS_NO_MEMORY;
						
						break;

					case RelationProcessorCore:
						processorCoreCount++;

						if(!logical_proc_info_add_by_id(dataex, &len, max_len, RelationProcessorCore, 0, ActiveProcessorMask, ptr->ProcessorCore.Flags))
							return STATUS_NO_MEMORY;
						// A hyperthreaded core supplies more than one logical processor.
						logicalProcessorCount += CountSetBits(ptr->ProcessorMask);
						break;

					case RelationCache:
						// Cache data is in ptr->Cache, one CACHE_DESCRIPTOR structure for each cache. 
						currentCache = &ptr->Cache;
						
						if (currentCache->Level == 1)
						{
							processorL1CacheCount++;
							cacheLevel1 = *currentCache;
						}
						else if (currentCache->Level == 2)
						{
							cacheLevel2 = *currentCache;
							processorL2CacheCount++;
						}
						else if (currentCache->Level == 3)
						{
							cacheLevel3 = *currentCache;
							processorL3CacheCount++;
						}
						if(!logical_proc_info_add_cache(data, dataex, &len, max_len, ActiveProcessorMask, currentCache))
							 return STATUS_NO_MEMORY;			
						break;

					case RelationProcessorPackage:
						// Logical processors share a physical package.
						DbgPrint("processor Packages\n");
						processorPackageCount++;
						if(!logical_proc_info_add_by_id(dataex, &len, max_len, RelationProcessorPackage, 0, ActiveProcessorMask, ptr->ProcessorCore.Flags))
							return STATUS_NO_MEMORY;			
						break;

					default:
						DbgPrint(TEXT("\nError: Unsupported LOGICAL_PROCESSOR_RELATIONSHIP value.\n"));
						break;
				}			
			}

			byteOffset += sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION);
			ptr++;
		}	
		
		lcpu_no = logicalProcessorCount;
	
	// pkgs_no = 1;
	// cores_no = processorCoreCount;

    // DbgPrint("Kernel32 :: create_logical_proc_info :: %u logical CPUs from %u physical cores across %u packages\n",
            // lcpu_no, cores_no, pkgs_no);

    // lcpu_per_core = lcpu_no / cores_no;
    // cores_per_package = cores_no / pkgs_no;
	
// //(DWORD)32 << 10; /* 16 KB */
    // memset(cache, 0, sizeof(cache));
    // cache[1].Level = 1;
	// cache[1].Size = cacheLevel1.Size;
    // cache[1].Type = CacheInstruction;
    // cache[1].Associativity = cacheLevel1.Associativity; /* reasonable default */
    // cache[1].LineSize = cacheLevel1.LineSize; /* reasonable default */
    // cache[2].Level = 1;
	// cache[2].Size = cacheLevel1.Size;
    // cache[2].Type = CacheData;
    // cache[2].Associativity = cacheLevel1.Associativity;
    // cache[2].LineSize = cacheLevel1.LineSize;
    // cache[3].Level = 2;
	// cache[3].Size = cacheLevel2.Size;
    // cache[3].Type = CacheUnified;
    // cache[3].Associativity = cacheLevel2.Associativity;
    // cache[3].LineSize = cacheLevel2.LineSize;
    // cache[4].Level = 3;
	// cache[4].Size = cacheLevel3.Size;
    // cache[4].Type = CacheUnified;
    // cache[4].Associativity = cacheLevel3.Associativity;
    // cache[4].LineSize = cacheLevel3.LineSize;
	
    // cache_sharing[1] = lcpu_per_core;
    // cache_sharing[2] = lcpu_per_core;
    // cache_sharing[3] = lcpu_per_core;
    // cache_sharing[4] = lcpu_no;
	}
	
	if(relationship == RelationGroup || relationship == RelationAll){

       logical_proc_info_add_group(dataex, &len, max_len, lcpu_no, all_cpus_mask);
	}

    if(data)
        *max_len = len * sizeof(**data);
    else
        *max_len = len;
	
	DbgPrint("create_logical_proc_info part 7\n");	

    return STATUS_SUCCESS;
}

/******************************************************************************
 * NtQuerySystemInformationEx [NTDLL.@] //Need be moved to NTEXT
 * ZwQuerySystemInformationEx [NTDLL.@]
 */
NTSTATUS WINAPI NtQuerySystemInformationExInternal(
	SYSTEM_INFORMATION_CLASS SystemInformationClass,
    LOGICAL_PROCESSOR_RELATIONSHIP relationship, 
	ULONG QueryLength, 
	void *SystemInformation, ULONG Length, ULONG *ResultLength)
{
    ULONG len = 0;
    NTSTATUS ret = STATUS_NOT_IMPLEMENTED;
	SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *buf;

    DbgPrint("(0x%08x,%p,%u,%p,%u,%p) stub\n", SystemInformationClass, relationship, QueryLength, SystemInformation,
        Length, ResultLength);

    // switch (SystemInformationClass) {
    // case SystemLogicalProcessorInformationEx:
     //   {
            

            // if (!Query || QueryLength < sizeof(DWORD))
            // {
                // ret = STATUS_INVALID_PARAMETER;
                // return ret;
            // }

            // if (*(DWORD*)Query != RelationAll)
                // DbgPrint("Relationship filtering not implemented: 0x%x\n", *(DWORD*)Query);

             len = 3 * sizeof(*buf);
             buf = RtlAllocateHeap(GetProcessHeap(), 0, len);
            // if (!buf)
            // {
                // ret = STATUS_NO_MEMORY;
                // return ret;
            // }

            ret = create_logical_proc_info(relationship, NULL, &buf, &len);
			DbgPrint("NtQuerySystemInformationExInternal:: Status: %0x%08x\n", ret);
            if (ret != STATUS_SUCCESS)
            {
                RtlFreeHeap(GetProcessHeap(), 0, buf);
                return ret;
            }

            if (Length >= len)
            {
                if (!SystemInformation)
                    ret = STATUS_ACCESS_VIOLATION;
                else
                    memcpy( SystemInformation, buf, len);
            }
            else
                ret = STATUS_INFO_LENGTH_MISMATCH;

            RtlFreeHeap(GetProcessHeap(), 0, buf);

     //       break;
    //    }
    // default:
        // FIXME("(0x%08x,%p,%u,%p,%u,%p) stub\n", SystemInformationClass, Query, QueryLength, SystemInformation,
            // Length, ResultLength);
        // break;
    // }

    if (ResultLength)
        *ResultLength = len;

    return ret;
}

/*
 * @implemented
 *
 * The grouped form of GetLogicalProcessorInformation. There is no processor
 * group support here, so everything sits in the one group and the answer is
 * built from the active processor mask rather than queried: a core record per
 * logical processor, one package covering them all, one NUMA node, and the
 * group itself. Caches are not described, which callers have to tolerate
 * anyway since a machine may report none.
 */
BOOL
WINAPI
GetLogicalProcessorInformationEx(
    IN LOGICAL_PROCESSOR_RELATIONSHIP RelationshipType,
    OUT PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Buffer,
    IN OUT PDWORD ReturnedLength)
{
    SYSTEM_BASIC_INFORMATION BasicInfo;
    NTSTATUS Status;
    KAFFINITY ActiveMask;
    ULONG ProcessorCount, Index;
    ULONG Needed = 0, Offset = 0;
    ULONG CoreSize, NodeSize, GroupSize;
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX Entry;
    BOOL WantCore, WantPackage, WantNode, WantGroup;

    if (!ReturnedLength)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    switch (RelationshipType)
    {
        case RelationProcessorCore:
        case RelationProcessorPackage:
        case RelationNumaNode:
        case RelationCache:
        case RelationGroup:
        case RelationAll:
            break;
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
    }

    Status = NtQuerySystemInformation(SystemBasicInformation,
                                      &BasicInfo,
                                      sizeof(BasicInfo),
                                      NULL);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return FALSE;
    }

    ActiveMask = BasicInfo.ActiveProcessorsAffinityMask;
    ProcessorCount = BasicInfo.NumberOfProcessors;

    WantCore = (RelationshipType == RelationAll) ||
               (RelationshipType == RelationProcessorCore);
    WantPackage = (RelationshipType == RelationAll) ||
                  (RelationshipType == RelationProcessorPackage);
    WantNode = (RelationshipType == RelationAll) ||
               (RelationshipType == RelationNumaNode);
    WantGroup = (RelationshipType == RelationAll) ||
                (RelationshipType == RelationGroup);

    /* Each record carries exactly one group, so the sizes are fixed */
    CoreSize = FIELD_OFFSET(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Processor) +
               FIELD_OFFSET(PROCESSOR_RELATIONSHIP, GroupMask) +
               sizeof(GROUP_AFFINITY);
    NodeSize = FIELD_OFFSET(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, NumaNode) +
               sizeof(NUMA_NODE_RELATIONSHIP);
    GroupSize = FIELD_OFFSET(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Group) +
                FIELD_OFFSET(GROUP_RELATIONSHIP, GroupInfo) +
                sizeof(PROCESSOR_GROUP_INFO);

    if (WantCore) Needed += CoreSize * ProcessorCount;
    if (WantPackage) Needed += CoreSize;
    if (WantNode) Needed += NodeSize;
    if (WantGroup) Needed += GroupSize;

    // HACK HACK: 
    // If there's nothing to return (like RelationCache)
    // just return TRUE with 0 bytes instead of throwing ERROR_INSUFFICIENT_BUFFER
    // and making some shitty caller loop 0-byte allocs
    if (Needed == 0)
    {
        *ReturnedLength = 0;
        return TRUE;
    }

    if (!Buffer || *ReturnedLength < Needed)
    {
        *ReturnedLength = Needed;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    RtlZeroMemory(Buffer, Needed);

#define NEXT_ENTRY(size) \
    (Entry = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)((PUCHAR)Buffer + Offset), \
     Entry->Size = (size), Offset += (size), Entry)

    if (WantCore)
    {
        for (Index = 0; Index < ProcessorCount; Index++)
        {
            NEXT_ENTRY(CoreSize);
            Entry->Relationship = RelationProcessorCore;
            Entry->Processor.Flags = 0; /* One logical processor per core */
            Entry->Processor.GroupCount = 1;
            Entry->Processor.GroupMask[0].Mask = (KAFFINITY)1 << Index;
            Entry->Processor.GroupMask[0].Group = 0;
        }
    }

    if (WantPackage)
    {
        NEXT_ENTRY(CoreSize);
        Entry->Relationship = RelationProcessorPackage;
        Entry->Processor.GroupCount = 1;
        Entry->Processor.GroupMask[0].Mask = ActiveMask;
        Entry->Processor.GroupMask[0].Group = 0;
    }

    if (WantNode)
    {
        NEXT_ENTRY(NodeSize);
        Entry->Relationship = RelationNumaNode;
        Entry->NumaNode.NodeNumber = 0;
        Entry->NumaNode.GroupCount = 1; // Don't ask me why...
        Entry->NumaNode.GroupMask.Mask = ActiveMask;
        Entry->NumaNode.GroupMask.Group = 0;
    }

    if (WantGroup)
    {
        NEXT_ENTRY(GroupSize);
        Entry->Relationship = RelationGroup;
        Entry->Group.MaximumGroupCount = 1;
        Entry->Group.ActiveGroupCount = 1;
        Entry->Group.GroupInfo[0].MaximumProcessorCount = (UCHAR)ProcessorCount;
        Entry->Group.GroupInfo[0].ActiveProcessorCount = (UCHAR)ProcessorCount;
        Entry->Group.GroupInfo[0].ActiveProcessorMask = ActiveMask;
    }

#undef NEXT_ENTRY

    *ReturnedLength = Needed;
    return TRUE;
}

// /***********************************************************************
 // *           GetLogicalProcessorInformationEx   (KERNEL32.@)
 // */
// BOOL WINAPI GetLogicalProcessorInformationEx(LOGICAL_PROCESSOR_RELATIONSHIP relationship, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *buffer, DWORD *len)
// {
    // NTSTATUS status;

    // DbgPrint("(%u,%p,%p)\n", relationship, buffer, len);

    // if (!len)
    // {
        // SetLastError( ERROR_INVALID_PARAMETER );
        // return FALSE;
    // }

    // status = NtQuerySystemInformationExInternal( 1, relationship, sizeof(relationship),
        // buffer, *len, len );
    // if (status == STATUS_INFO_LENGTH_MISMATCH)
    // {
        // SetLastError( ERROR_INSUFFICIENT_BUFFER );
        // return FALSE;
    // }
    // if (status != STATUS_SUCCESS)
    // {
        // SetLastError( RtlNtStatusToDosError( status ) );
        // return FALSE;
    // }
    // return TRUE;
// }
 
/***********************************************************************
 *           InitializeProcThreadAttributeList   (kernelex.@)
 */
BOOL WINAPI InitializeProcThreadAttributeList(LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList,DWORD dwAttributeCount,DWORD dwFlags,PSIZE_T lpSize)
{
	BOOL Result;
	SIZE_T RequiredSize;
		
	if (dwFlags!=0)
	{
		BaseSetLastNTError(STATUS_INVALID_PARAMETER_3);
		return FALSE;
	}
	if (dwAttributeCount>ProcThreadAttributeMax)	//Win7这个值为8，Win8则为12
	{
		BaseSetLastNTError(STATUS_INVALID_PARAMETER_2);
		return FALSE;
	}
	
	RequiredSize=dwAttributeCount*sizeof(PROC_THREAD_ATTRIBUTE)+FIELD_OFFSET(PROC_THREAD_ATTRIBUTE_LIST,AttributeList);
	if (lpAttributeList==NULL || *lpSize<RequiredSize)
	{
		RtlSetLastWin32Error(ERROR_INSUFFICIENT_BUFFER);
		Result=FALSE;
	}
	else
	{
		lpAttributeList->AttributeFlags=0;
		lpAttributeList->ExtendedEntry=NULL;
		lpAttributeList->MaxCount=dwAttributeCount;
		lpAttributeList->Count=0;
		Result=TRUE;
	}
	*lpSize=RequiredSize;
	return Result;
}

/***********************************************************************
 *           UpdateProcThreadAttribute   (kernelex.@)
 */
BOOL WINAPI UpdateProcThreadAttribute(LPPROC_THREAD_ATTRIBUTE_LIST lpAttributeList,DWORD dwFlags,
	DWORD_PTR Attribute,PVOID lpValue,SIZE_T cbSize,PVOID lpPreviousValue,PSIZE_T lpReturnSize)
{
	DWORD AttributeFlag;
	PROC_THREAD_ATTRIBUTE* Entry;
	DWORD dwExtendedFlags;
	
	if (dwFlags&(~PROC_THREAD_ATTRIBUTE_FLAG_REPLACE_EXTENDEDFLAGS))
	{
		BaseSetLastNTError(STATUS_INVALID_PARAMETER_2);
		return FALSE;
	}

	AttributeFlag=1<<(Attribute&PROC_THREAD_ATTRIBUTE_NUMBER);
	//只有PROC_THREAD_ATTRIBUTE_EXTENDED_FLAGS才带有PROC_THREAD_ATTRIBUTE_ADDITIVE
	if ((Attribute&PROC_THREAD_ATTRIBUTE_ADDITIVE)==0) 
	{
		if (lpAttributeList->Count==lpAttributeList->MaxCount)
		{
			BaseSetLastNTError(STATUS_UNSUCCESSFUL);
			return FALSE;
		}
		if (lpAttributeList->AttributeFlags&AttributeFlag)
		{
			BaseSetLastNTError(STATUS_OBJECT_NAME_EXISTS);
			return FALSE;
		}
		if (lpPreviousValue!=NULL)
		{
			BaseSetLastNTError(STATUS_INVALID_PARAMETER_6);
			return FALSE;
		}
		if (dwFlags&PROC_THREAD_ATTRIBUTE_FLAG_REPLACE_EXTENDEDFLAGS)
		{
			BaseSetLastNTError(STATUS_INVALID_PARAMETER_2);
			return FALSE;
		}
	}
	//已知的所有Attribute都带有PROC_THREAD_ATTRIBUTE_INPUT
	//也许微软内部的代码会利用lpReturnSize输出点什么
	if ((Attribute&PROC_THREAD_ATTRIBUTE_INPUT) && lpReturnSize!=NULL)
	{
		BaseSetLastNTError(STATUS_INVALID_PARAMETER_7);
		return FALSE;
	}

	Entry=(PROC_THREAD_ATTRIBUTE*)((BYTE*)lpAttributeList+
		lpAttributeList->Count*sizeof(PROC_THREAD_ATTRIBUTE)+FIELD_OFFSET(PROC_THREAD_ATTRIBUTE_LIST,AttributeList));

	switch (Attribute)	//Attribute = (Number | Thread | Input | Additive)
	{
	case PROC_THREAD_ATTRIBUTE_PARENT_PROCESS:	//0, 0, 0x20000, 0
		if (cbSize!=sizeof(HANDLE))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_HANDLE_LIST:		//2, 0, 0x20000, 0
		if (cbSize==0 || (cbSize&3))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_PREFERRED_NODE:	//4, 0, 0x20000, 0
		if (cbSize!=sizeof(USHORT))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY:	//7, 0, 0x20000, 0
		if (cbSize!=sizeof(DWORD) && cbSize!=sizeof(DWORD64))	//Win8开始允许DWORD64
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_GROUP_AFFINITY:	//3, 0x10000, 0x20000, 0
		if (cbSize!=sizeof(GROUP_AFFINITY))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_IDEAL_PROCESSOR:	//5, 0x10000, 0x20000, 0
		if (cbSize!=sizeof(PROCESSOR_NUMBER))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	//此标记及对应的函数CreateUmsThreadContext仅在64位系统才有，Win7和Win8都是如此
	//注意，在64位下，sizeof(UMS_CREATE_THREAD_ATTRIBUTES)为24，而在32位下为12
	case PROC_THREAD_ATTRIBUTE_UMS_THREAD:		//6, 0x10000, 0x20000, 0
		if (cbSize!=sizeof(UMS_CREATE_THREAD_ATTRIBUTES))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_EXTENDED_FLAGS:	//1, 0, 0x20000, 0x40000
		if (cbSize!=sizeof(DWORD))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	//下面3个仅Win8以上支持
	case PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES:	//9, 0, 0x20000, 0
		if (cbSize!=16)	//sizeof(SECURITY_CAPABILITIES)，32位是16，64位是24
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_CONSOLE_REFERENCE:		//10, 0, 0x20000, 0
		if (cbSize!=sizeof(HANDLE))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	case PROC_THREAD_ATTRIBUTE_PROTECTION_LEVEL:		//11, 0, 0x20000, 0
		if (cbSize!=sizeof(DWORD))
		{
			BaseSetLastNTError(STATUS_INFO_LENGTH_MISMATCH);
			return FALSE;
		}
		break;
	default:
		// BaseSetLastNTError(STATUS_NOT_SUPPORTED);
		// return FALSE;
		// break;
        return TRUE;
        break;		
	}
	//原代码中这段代码和检查大小放在一起
	if (Attribute==PROC_THREAD_ATTRIBUTE_EXTENDED_FLAGS)
	{
		DWORD dwPreviousExtendedFlags;
		//没有ExtendedEntry，就将当前Entry设为ExtendedEntry
		if (lpAttributeList->ExtendedEntry==NULL)
		{
			lpAttributeList->ExtendedEntry=Entry;
			dwPreviousExtendedFlags=0;
		}
		else	//存在ExtendedEntry，取出之前的ExtendedEntry
		{
			Entry=lpAttributeList->ExtendedEntry;
			dwPreviousExtendedFlags=(DWORD)Entry->lpValue;
			AttributeFlag=0;
		}
		//取出新的ExtendedFlags，根据dwFlags决定是替换原值还是保留并添加新值
		dwExtendedFlags=*(DWORD*)lpValue;
		if (dwExtendedFlags&0xFFFFFFFC)	//Win8是0xFFFFFFF8；Win7可用2位，Win8可用4位
		{
			BaseSetLastNTError(STATUS_INVALID_PARAMETER);
			return FALSE;
		}
		if ((dwFlags&PROC_THREAD_ATTRIBUTE_FLAG_REPLACE_EXTENDEDFLAGS)==0)
			dwExtendedFlags=dwExtendedFlags|dwPreviousExtendedFlags;
		if (lpPreviousValue!=NULL)
			*(DWORD*)lpPreviousValue=dwPreviousExtendedFlags;
		//Win7原代码借用lpAttributeList存储lpValue，这里直接修改lpValue
		lpValue=(PVOID)dwExtendedFlags;
	}
	//如果是ExtendedFlags，仅更新lpValue，否则添加新项
	Entry->lpValue=lpValue;
	if (AttributeFlag!=0)
	{
		Entry->Attribute=Attribute;
		Entry->cbSize=cbSize;
		lpAttributeList->Count++;
		lpAttributeList->AttributeFlags|=AttributeFlag;
	}
	return TRUE;
}

/***********************************************************************
 *           DeleteProcThreadAttributeList   (kernelex.@)
 */
void WINAPI DECLSPEC_HOTPATCH DeleteProcThreadAttributeList( struct _PROC_THREAD_ATTRIBUTE_LIST *list )
{
    return;
}

/*
 * @unimplemented
*/
HRESULT
WINAPI
RegisterApplicationRecoveryCallback(
	IN APPLICATION_RECOVERY_CALLBACK pRecoveyCallback,
    IN PVOID pvParameter  OPTIONAL,
    DWORD dwPingInterval,
    DWORD dwFlags
)
{
    UNIMPLEMENTED;
    return S_OK;
}

/*
 * @unimplemented
 */
HRESULT
WINAPI
RegisterApplicationRestart(
	IN PCWSTR pwzCommandline  OPTIONAL,
    IN DWORD dwFlags
)
{
    UNIMPLEMENTED;
    return S_OK;
}

HRESULT 
WINAPI 
UnregisterApplicationRestart(void)
{
	SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
	return 0;
}

HRESULT 
WINAPI 
UnregisterApplicationRecoveryCallback(void)
{
	SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
	return 0;	
}

/**********************************************************************
 * TlsAlloc             [KERNEL32.@]
 *
 * Allocates a thread local storage index.
 *
 * RETURNS
 *    Success: TLS index.
 *    Failure: 0xFFFFFFFF
 */
DWORD WINAPI TlsAlloc( void )
{
    DWORD index;
    PEB * const peb = NtCurrentTeb()->ProcessEnvironmentBlock;

    RtlAcquirePebLock();
    index = RtlFindClearBitsAndSet( peb->TlsBitmap, 1, 1 );
    if (index != ~0U) NtCurrentTeb()->TlsSlots[index] = 0; /* clear the value */
    else
    {
        index = RtlFindClearBitsAndSet( peb->TlsExpansionBitmap, 1, 0 );
        if (index != ~0U)
        {
            if (!NtCurrentTeb()->TlsExpansionSlots &&
                !(NtCurrentTeb()->TlsExpansionSlots = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY,
                                         8 * sizeof(peb->TlsExpansionBitmapBits) * sizeof(void*) )))
            {
                RtlClearBits( peb->TlsExpansionBitmap, index, 1 );
                index = ~0U;
                SetLastError( ERROR_NOT_ENOUGH_MEMORY );
            }
            else
            {
                NtCurrentTeb()->TlsExpansionSlots[index] = 0; /* clear the value */
                index += TLS_MINIMUM_AVAILABLE;
            }
        }
        else SetLastError( ERROR_NO_MORE_ITEMS );
    }
    RtlReleasePebLock();
    return index;
}


/**********************************************************************
 * TlsFree              [KERNEL32.@]
 *
 * Releases a thread local storage index, making it available for reuse.
 *
 * PARAMS
 *    index [in] TLS index to free.
 *
 * RETURNS
 *    Success: TRUE
 *    Failure: FALSE
 */
BOOL WINAPI TlsFree( DWORD index )
{
    BOOL ret;

    RtlAcquirePebLock();
    if (index >= TLS_MINIMUM_AVAILABLE)
    {
        ret = RtlAreBitsSet( NtCurrentTeb()->ProcessEnvironmentBlock->TlsExpansionBitmap, index - TLS_MINIMUM_AVAILABLE, 1 );
        if (ret) RtlClearBits( NtCurrentTeb()->ProcessEnvironmentBlock->TlsExpansionBitmap, index - TLS_MINIMUM_AVAILABLE, 1 );
    }
    else
    {
        ret = RtlAreBitsSet( NtCurrentTeb()->ProcessEnvironmentBlock->TlsBitmap, index, 1 );
        if (ret) RtlClearBits( NtCurrentTeb()->ProcessEnvironmentBlock->TlsBitmap, index, 1 );
    }
    if (ret) NtSetInformationThread( GetCurrentThread(), ThreadZeroTlsCell, &index, sizeof(index) );
    else SetLastError( ERROR_INVALID_PARAMETER );
    RtlReleasePebLock();
    return ret;
}


/**********************************************************************
 * TlsGetValue          [KERNEL32.@]
 *
 * Gets value in a thread's TLS slot.
 *
 * PARAMS
 *    index [in] TLS index to retrieve value for.
 *
 * RETURNS
 *    Success: Value stored in calling thread's TLS slot for index.
 *    Failure: 0 and GetLastError() returns NO_ERROR.
 */
LPVOID WINAPI TlsGetValue( DWORD index )
{
    LPVOID ret;

    if (index < TLS_MINIMUM_AVAILABLE)
    {
        ret = NtCurrentTeb()->TlsSlots[index];
    }
    else
    {
        index -= TLS_MINIMUM_AVAILABLE;
        if (index >= 8 * sizeof(NtCurrentTeb()->ProcessEnvironmentBlock->TlsExpansionBitmapBits))
        {
            SetLastError( ERROR_INVALID_PARAMETER );
            return NULL;
        }
        if (!NtCurrentTeb()->TlsExpansionSlots) ret = NULL;
        else ret = NtCurrentTeb()->TlsExpansionSlots[index];
    }
    SetLastError( ERROR_SUCCESS );
    return ret;
}


/**********************************************************************
 * TlsSetValue          [KERNEL32.@]
 *
 * Stores a value in the thread's TLS slot.
 *
 * PARAMS
 *    index [in] TLS index to set value for.
 *    value [in] Value to be stored.
 *
 * RETURNS
 *    Success: TRUE
 *    Failure: FALSE
 */
BOOL WINAPI TlsSetValue( DWORD index, LPVOID value )
{
    if (index < TLS_MINIMUM_AVAILABLE)
    {
        NtCurrentTeb()->TlsSlots[index] = value;
    }
    else
    {
        index -= TLS_MINIMUM_AVAILABLE;
        if (index >= 8 * sizeof(NtCurrentTeb()->ProcessEnvironmentBlock->TlsExpansionBitmapBits))
        {
            SetLastError( ERROR_INVALID_PARAMETER );
            return FALSE;
        }
        if (!NtCurrentTeb()->TlsExpansionSlots &&
            !(NtCurrentTeb()->TlsExpansionSlots = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY,
                         8 * sizeof(NtCurrentTeb()->ProcessEnvironmentBlock->TlsExpansionBitmapBits) * sizeof(void*) )))
        {
            SetLastError( ERROR_NOT_ENOUGH_MEMORY );
            return FALSE;
        }
        NtCurrentTeb()->TlsExpansionSlots[index] = value;
    }
    return TRUE;
}

BOOL 
WINAPI 
QueryProcessCycleTime(
  _In_  HANDLE   ThreadHandle,
  _Out_ PULONG64 CycleTime
)
{
	LARGE_INTEGER ltime;
	UINT32 cycles; 
	BOOL resp;
	
	resp = QueryPerformanceCounter(&ltime);

	cycles = (UINT32) ((ltime.QuadPart >> 8) & 0xFFFFFFF);	
	
	*CycleTime = cycles;
	return resp;
}

BOOL 
WINAPI 
QueryIdleProcessorCycleTime(
  _Inout_  PULONG   BufferLength,
  _Out_ PULONG64 CycleTime
)
{
	LARGE_INTEGER ltime;
	UINT32 cycles; 
	BOOL resp;	
	
	resp = QueryPerformanceCounter(&ltime);

	cycles = (UINT32) ((ltime.QuadPart >> 8) & 0xFFFFFFF);	
	
	*CycleTime = cycles;
	*BufferLength = sizeof(cycles);
	return resp;
}


BOOL 
WINAPI 
QueryIdleProcessorCycleTimeEx(
  _In_    USHORT   Group,
  _Inout_ PULONG   BufferLength,
  _Out_   PULONG64 ProcessorIdleCycleTime
)
{
	return QueryIdleProcessorCycleTime(BufferLength, ProcessorIdleCycleTime);
}

BOOL 
WINAPI 
SetProcessAffinityUpdateMode(
  _In_ HANDLE ProcessHandle,
  _In_ DWORD  dwFlags
)
{
	//We don't support this feature for now
	return TRUE;
}

BOOL 
WINAPI 
QueryProcessAffinityUpdateMode(
  _In_      HANDLE ProcessHandle,
  _Out_opt_ LPDWORD lpdwFlags
)
{
    if (!lpdwFlags) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    //We don't support this feature for now, setting disabling feature
    *lpdwFlags = 0;
    return TRUE;
}

DWORD 
WINAPI GetMaximumProcessorCount(WORD GroupNumber)
/*
  Some of this may seem a little odd, but I found when testing the functions on Vista systems that had
  hyperthreading disabled in BIOS, that the output was "switched around".

  GetMaximumProcessorCount seems like it should have used the variable ntoskrnl!KeNumberProcessors which is placed in the
  SYSTEM_BASIC_INFORMATION struct at member NumberOfProcessors (KeQueryMaximumProcessorCount returns KeNumberProcessors as well).

  GetActiveProcessorCount should have used the affinity mask at member ActiveProcessorsAffinityMask (ntoskrnl!KeActiveProcessors)

  But the resulting output was as follows (on a 6C/12T system with HT disabled): 
  GetMaximumProcessorCount returns 6 (logical processors)
  GetActiveProcessorCount returns 12 (logical processors)

  Not good. CPU-Z will not load with these results.

  The functions were swapped around, and provided satisfactory results for CPU-Z (and presumably other
  hardware verification software). And most importantly the results now reflect what
  you would get with the official functions, but with lower overhead.
*/
{
	DWORD MaximumProcessorCount;
	NTSTATUS Status;
	INT i;
	SYSTEM_BASIC_INFORMATION sysbasic;
	if(GroupNumber != 0 && GroupNumber != ALL_PROCESSOR_GROUPS)
		return 0;
	else
	{
		Status = NtQuerySystemInformation(SystemBasicInformation, &sysbasic, sizeof(SYSTEM_BASIC_INFORMATION), NULL);	
		if (Status < 0)
		{
			BaseSetLastNTError(Status);
			return 0;
		}
      
		MaximumProcessorCount = 0;

#ifdef _X86_
		for(i = 0; i < 32; i++) // Maximum of 32 processors on x86 Windows;
#else
        for(i = 0; i < 64; i++)
#endif
		if(sysbasic.ActiveProcessorsAffinityMask & 1 << i)
			++MaximumProcessorCount;

		return MaximumProcessorCount;
	}
}

WORD 
WINAPI 
GetMaximumProcessorGroupCount(void)
{
	//Windows XP/2003 don't support more than 64 processors, so, we have only one processor group
	return 1;
}

WORD 
WINAPI 
GetActiveProcessorGroupCount(void)
{
	//Windows XP/2003 don't support more than 64 processors, so, we have only one processor group
	return 1;
}


DWORD WINAPI GetActiveProcessorCount(WORD GroupNumber)
{
	NTSTATUS Status;
	SYSTEM_BASIC_INFORMATION sysbasic;
	if(GroupNumber != 0 && GroupNumber != ALL_PROCESSOR_GROUPS)
	{
		return 0;
	}
	else
	{
		Status = NtQuerySystemInformation(SystemBasicInformation, &sysbasic, sizeof(SYSTEM_BASIC_INFORMATION), NULL);	
		if (Status < 0)
		{
			BaseSetLastNTError(Status);
			return 0;
		}
		return sysbasic.NumberOfProcessors;
	}

}

/***********************************************************************
  *          IsProcessorFeaturePresent   [KERNEL32.@]
  *
  * Determine if the cpu supports a given feature.
  * 
  * RETURNS
  *  TRUE, If the processor supports feature,
  *  FALSE otherwise.
  */
BOOL 
WINAPI 
IsProcessorFeaturePresentInternal (
	DWORD feature  
)
{
	BOOL resp = FALSE;
	//Hack, need implement on kernel
	switch(feature){
		case PF_SSE3_INSTRUCTIONS_AVAILABLE:
		{
			//Is Pentium or above Processor?
			resp = TRUE;
			break;
		}
		case PF_COMPARE_EXCHANGE128:
		{
			//Maybe get error on early AMD64 Processors
			resp = TRUE;
			break;
		}
		case PF_COMPARE64_EXCHANGE128:
		{
			//Is avaliable on AMD?
			resp = TRUE;
			break;
		}
		case PF_XSAVE_ENABLED:
		{
			resp = TRUE;
			break;
		}
		case PF_SSSE3_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}
		case PF_SSE4_1_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}
		case PF_SSE4_2_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}		
		case PF_AVX_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}
		case PF_AVX2_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}
		case PF_AVX512F_INSTRUCTIONS_AVAILABLE:
		{
			resp = TRUE;
			break;
		}		
		default:
		{
			resp = IsProcessorFeaturePresent(feature);
			break;
		}
	};
	return resp;
}

/***********************************************************************
 *           CreateUmsCompletionList   (KERNEL32.@)
 */
BOOL WINAPI CreateUmsCompletionList(PUMS_COMPLETION_LIST *list)
{
    FIXME( "%p: stub\n", list );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           CreateUmsThreadContext   (KERNEL32.@)
 */
BOOL WINAPI CreateUmsThreadContext(PUMS_CONTEXT *ctx)
{
    FIXME( "%p: stub\n", ctx );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           DeleteUmsCompletionList   (KERNEL32.@)
 */
BOOL WINAPI DeleteUmsCompletionList(PUMS_COMPLETION_LIST list)
{
    FIXME( "%p: stub\n", list );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           DeleteUmsThreadContext   (KERNEL32.@)
 */
BOOL WINAPI DeleteUmsThreadContext(PUMS_CONTEXT ctx)
{
    FIXME( "%p: stub\n", ctx );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           DequeueUmsCompletionListItems   (KERNEL32.@)
 */
BOOL WINAPI DequeueUmsCompletionListItems(void *list, DWORD timeout, PUMS_CONTEXT *ctx)
{
    FIXME( "%p,%08x,%p: stub\n", list, timeout, ctx );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           EnterUmsSchedulingMode   (KERNEL32.@)
 */
BOOL WINAPI EnterUmsSchedulingMode(UMS_SCHEDULER_STARTUP_INFO *info)
{
    FIXME( "%p: stub\n", info );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           ExecuteUmsThread   (KERNEL32.@)
 */
BOOL WINAPI ExecuteUmsThread(PUMS_CONTEXT ctx)
{
    FIXME( "%p: stub\n", ctx );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           GetCurrentUmsThread   (KERNEL32.@)
 */
PUMS_CONTEXT WINAPI GetCurrentUmsThread(void)
{
    FIXME( "stub\n" );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           GetNextUmsListItem   (KERNEL32.@)
 */
PUMS_CONTEXT WINAPI GetNextUmsListItem(PUMS_CONTEXT ctx)
{
    FIXME( "%p: stub\n", ctx );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return NULL;
}

/***********************************************************************
 *           GetUmsCompletionListEvent   (KERNEL32.@)
 */
BOOL WINAPI GetUmsCompletionListEvent(PUMS_COMPLETION_LIST list, HANDLE *event)
{
    FIXME( "%p,%p: stub\n", list, event );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           QueryUmsThreadInformation   (KERNEL32.@)
 */
BOOL WINAPI QueryUmsThreadInformation(PUMS_CONTEXT ctx, UMS_THREAD_INFO_CLASS class,
                                       void *buf, ULONG length, ULONG *ret_length)
{
    FIXME( "%p,%08x,%p,%08x,%p: stub\n", ctx, class, buf, length, ret_length );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           SetUmsThreadInformation   (KERNEL32.@)
 */
BOOL WINAPI SetUmsThreadInformation(PUMS_CONTEXT ctx, UMS_THREAD_INFO_CLASS class,
                                     void *buf, ULONG length)
{
    FIXME( "%p,%08x,%p,%08x: stub\n", ctx, class, buf, length );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/***********************************************************************
 *           UmsThreadYield   (KERNEL32.@)
 */
BOOL WINAPI UmsThreadYield(void *param)
{
    FIXME( "%p: stub\n", param );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/**********************************************************************
 *           SetProcessMitigationPolicy     (KERNEL32.@)
 */
BOOL WINAPI SetProcessMitigationPolicy(PROCESS_MITIGATION_POLICY policy, void *buffer, SIZE_T length)
{
    //FIXME("(%d, %p, %lu): stub\n", policy, buffer, length);
	
	// if (policy == ProcessSystemCallDisablePolicy)
		// globalPolicy = (PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY)(ULONG_PTR)buffer;

    return TRUE;
}

/**********************************************************************
 *           GetProcessMitigationPolicy     (KERNEL32.@)
 */
BOOL WINAPI GetProcessMitigationPolicy(HANDLE hProcess, PROCESS_MITIGATION_POLICY policy, void *buffer, SIZE_T length)
{
    if (!buffer)
        return FALSE;
    memset(buffer, 0, length);
    //FIXME("(%p, %u, %p, %lu): stub\n", hProcess, policy, buffer, length);

    return TRUE;
}

/***********************************************************************
 *           GetProcessGroupAffinity   (kernelex.@)
 */
BOOL WINAPI GetProcessGroupAffinity(HANDLE hProcess, PUSHORT GroupCount, PUSHORT GroupArray)
{
	USHORT LastGroupCount;
    if (!GroupCount) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    LastGroupCount = *GroupCount;
    *GroupCount = 1;
    if(LastGroupCount == 0)
    {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    if(!GetProcessId(hProcess))
        return FALSE;
    GroupArray[0] = 1;
    return TRUE;
}

/***********************************************************************
 *           SetProcessGroupAffinity   (kernelex.@)
 */
BOOL WINAPI DECLSPEC_HOTPATCH SetProcessGroupAffinity( HANDLE process, const GROUP_AFFINITY *new,
                                                       GROUP_AFFINITY *old )
{
    //FIXME( "(%p,%p,%p): stub\n", process, new, old );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return TRUE;
}

// BOOL WINAPI IsWow64Process2(HANDLE hProcess, PUSHORT pProcessMachine, PUSHORT pNativeMachine)
// /*
  // An enhanced version of IsWow64Process() introduced with Windows 10 1511.
  // Not only does it determine if the process is running under WOW64, but it also determines the
  // WOW64 and native platforms.
// */
// {
	// BOOL Wow64Process;
	// BOOL Wow64CurrentProcess;
	
	// if(!pProcessMachine)
	// {
		// SetLastError(ERROR_INVALID_PARAMETER);
		// return FALSE;
	// }
	
    // if(!IsWow64Process(hProcess, &Wow64Process) || !IsWow64Process(GetCurrentProcess(), &Wow64CurrentProcess))
	// {
        // return FALSE;
	// }
	
	// if(!Wow64Process)
	// {
		// *pProcessMachine = IMAGE_FILE_MACHINE_UNKNOWN;
	// }
	// else
	// {
    // #ifdef _AMD64_
        // *pProcessMachine = Wow64Process ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386; // Yeaa....
    // #else
        // if (Wow64CurrentProcess)
		// {
            // *pProcessMachine = Wow64CurrentProcess ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64; // This is on a 64 bit system
        // } else {
            // *pProcessMachine = IMAGE_FILE_MACHINE_I386; // TODO: look at 16-bit process behavior (NTVDM)
        // }
    // #endif		
	// }
	
    // if(pNativeMachine)
    // {
        // #ifdef _AMD64_
            // *pNativeMachine = IMAGE_FILE_MACHINE_AMD64; // The true successor to IsWow64Process can only return AMD64.
        // #else
            // *pNativeMachine = Wow64CurrentProcess ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
        // #endif
    // }
	
	// return TRUE;
// }

BOOL WINAPI IsWow64Process2(HANDLE hProcess, PUSHORT pProcessMachine, PUSHORT pNativeMachine)
/*
  An enhanced version of IsWow64Process() introduced with Windows 10 1511.
  Not only does it determine if the process is running under WOW64, but it also determines the
  WOW64 and native platforms.
*/
{
	BOOL Wow64Process;
	BOOL Wow64CurrentProcess;
	
	if(!pProcessMachine)
	{
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	
    if(!IsWow64Process(hProcess, &Wow64Process) || !IsWow64Process(GetCurrentProcess(), &Wow64CurrentProcess))
	{
        return FALSE;
	}
	
	if(!Wow64Process)
	{
		*pProcessMachine = IMAGE_FILE_MACHINE_UNKNOWN;
	}
	else
	{
    #ifdef _AMD64_
        *pProcessMachine = Wow64Process ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386; // Yeaa....
    #else
        if (Wow64CurrentProcess)
		{
            *pProcessMachine = Wow64Process ? IMAGE_FILE_MACHINE_I386 : IMAGE_FILE_MACHINE_AMD64; // This is on a 64 bit system
        } else {
            *pProcessMachine = IMAGE_FILE_MACHINE_I386; // TODO: look at 16-bit process behavior (NTVDM)
        }
    #endif		
	}
	
    if(pNativeMachine)
    {
        #ifdef _AMD64_
            *pNativeMachine = IMAGE_FILE_MACHINE_AMD64; // The true successor to IsWow64Process can only return AMD64.
        #else
            *pNativeMachine = Wow64CurrentProcess ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
        #endif
    }
	
	return TRUE;
}

int GetProcessUserModeExceptionPolicy(int a1)
{
  BaseSetLastNTError(STATUS_NOT_SUPPORTED);
  return 0;
}

BOOL
WINAPI
SetProcessInformation(
	_In_ HANDLE _hProcess,
	_In_ PROCESS_INFORMATION_CLASS _eProcessInformationClass,
	_In_reads_bytes_(_cbProcessInformationSize) LPVOID _pProcessInformation,
	_In_ DWORD _cbProcessInformationSize
)
{
	NTSTATUS Status;
			
	// if (const auto _pfnSetProcessInformation = try_get_SetProcessInformation())
	// {
		// return _pfnSetProcessInformation(_hProcess, _eProcessInformationClass, _pProcessInformation, _cbProcessInformationSize);
	// }

	if (_pProcessInformation == NULL || (DWORD)_eProcessInformationClass >= (DWORD)ProcessInformationClassMax)
	{
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
			
	if (_eProcessInformationClass == ProcessMemoryPriority)
	{
		if (_cbProcessInformationSize != sizeof(MEMORY_PRIORITY_INFORMATION))
		{
			SetLastError(ERROR_INVALID_PARAMETER);
			return FALSE;
		}
		// PAGE_PRIORITY_INFORMATION
		Status = NtSetInformationProcess(_hProcess, ProcessPagePriority, _pProcessInformation, sizeof(DWORD));
	}
	else
	{
		SetLastError(ERROR_NOT_SUPPORTED);
		return FALSE;
	}

	if (Status >= 0)
		return TRUE;

	BaseSetLastNTError(Status);
	return FALSE;
}

/*
 * @unimplemented
 */
HRESULT
WINAPI
GetApplicationRecoveryCallback(IN HANDLE hProcess,
                               OUT APPLICATION_RECOVERY_CALLBACK* pRecoveryCallback,
                               OUT PVOID* ppvParameter,
                               PDWORD dwPingInterval,
                               PDWORD dwFlags)
{
    UNIMPLEMENTED;
    return E_FAIL;
}

BOOL 
WINAPI 
GetProcessInformation(HANDLE ProcessHandle, PROCESS_INFORMATION_CLASS ProcessInformationClass,
    LPVOID ProcessInformation, DWORD ProcessInformationSize) {
    NTSTATUS st;
    PROCESSINFOCLASS NtProcessInfoClass;

    if (ProcessInformationClass >= ProcessInformationClassMax) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    switch (ProcessInformationClass) {
    case ProcessMemoryPriority:
        NtProcessInfoClass = 0x27;
        break;
    default: // Unsupported in kernelmode, maybe add a DbgPrint
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    st = NtQueryInformationProcess(
        ProcessHandle,
        NtProcessInfoClass,
        ProcessInformation,
        ProcessInformationSize,
        NULL);
    
    if (NT_SUCCESS(st)) {
        return TRUE;
    } else {
        BaseSetLastNTError(st);
        return FALSE;
    }
}

/***********************************************************************
 *           SetProcessDefaultCpuSets   (kernelbase.@)
 */
BOOL WINAPI SetProcessDefaultCpuSets(HANDLE process, const ULONG *cpu_set_ids, ULONG count)
{
    //FIXME( "process %p, cpu_set_ids %p, count %lu stub.\n", process, cpu_set_ids, count );

    return TRUE;
}

BOOL WINAPI IsUserCetAvaliableInEnvironment(DWORD UserCetEnvironment) {
    return FALSE;
}

BOOL WINAPI IsProcessCritical(HANDLE proc, PBOOL Critical) {
    ULONG isCritical;
    NTSTATUS status;
    if (!Critical) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    
    status = NtQueryInformationProcess(proc, ProcessBreakOnTermination, &isCritical, sizeof(ULONG), NULL);
    if (NT_SUCCESS(status)) {
        *Critical = (isCritical != 0);
        return TRUE;
    }
    
    BaseSetLastNTError(status);
    return FALSE;
}

BOOL HasExportedFunction(LPCWSTR filePath, LPCSTR targetFunction) {
    HANDLE hFile;
    HANDLE hMapping;
    LPVOID baseAddress;
    PIMAGE_NT_HEADERS nt_headers;
    ULONG exportSize;
    PIMAGE_EXPORT_DIRECTORY exportDir;
    DWORD *nameRVAs;
    DWORD i;
	DWORD NumberOfNames;
    PIMAGE_DOS_HEADER dos_header;
    WORD machine;

    // Verifica extensão ".exe"
    {
        const WCHAR *ext = wcsrchr(filePath, L'.');
        if (!ext || lstrcmpiW(ext, L".exe") != 0) {
            return FALSE;
        }
    }

    hFile = CreateFileW(filePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        return FALSE;
    }

    hMapping = CreateFileMappingW(hFile, NULL, PAGE_READONLY | SEC_IMAGE, 0, 0, NULL);
    if (!hMapping) {
        CloseHandle(hFile);
        return FALSE;
    }

    baseAddress = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 0);
    if (!baseAddress) {
        CloseHandle(hMapping);
        CloseHandle(hFile);
        return FALSE;
    }

    // Verifica assinatura do DOS Header
    dos_header = (PIMAGE_DOS_HEADER)baseAddress;
    if (dos_header->e_magic != IMAGE_DOS_SIGNATURE) {
        goto cleanup;
    }

    // Verifica assinatura do NT Header
    nt_headers = (PIMAGE_NT_HEADERS)RtlImageNtHeader(baseAddress);
    if (!nt_headers || nt_headers->Signature != IMAGE_NT_SIGNATURE) {
        goto cleanup;
    }

    machine = nt_headers->FileHeader.Machine;
    if (machine != IMAGE_FILE_MACHINE_I386 && machine != IMAGE_FILE_MACHINE_AMD64) {
        goto cleanup;
    }

    exportSize = 0;
    exportDir = (PIMAGE_EXPORT_DIRECTORY)RtlImageDirectoryEntryToData(
        baseAddress, TRUE, IMAGE_DIRECTORY_ENTRY_EXPORT, &exportSize);

    if (!exportDir || exportSize == 0) {
        goto cleanup;
    }

    nameRVAs = (DWORD *)((BYTE *)baseAddress + exportDir->AddressOfNames);
	_try{
		NumberOfNames = exportDir->NumberOfNames;
		if(NumberOfNames > 0){
			for (i = 0; i < NumberOfNames; i++) {
				char *funcName = (char *)((BYTE *)baseAddress + nameRVAs[i]);
				if (lstrcmpiA(funcName, targetFunction) == 0) {
					UnmapViewOfFile(baseAddress);
					CloseHandle(hMapping);
					CloseHandle(hFile);
					return TRUE;
				}
			}
		}
	}__except ( EXCEPTION_EXECUTE_HANDLER ) {
		return FALSE;
	}

cleanup:
    UnmapViewOfFile(baseAddress);
    CloseHandle(hMapping);
    CloseHandle(hFile);
    return FALSE;
}

BOOL 
CheckIsChromiumBasedExe(
	LPCWSTR lpApplicationName
){
	if (wcsstr(lpApplicationName, L"Skype") || 
		wcsstr(lpApplicationName, L"explorer") || 
		wcsstr(lpApplicationName, L"svchost") || 
		wcsstr(lpApplicationName, L"userinit") || 
		wcsstr(lpApplicationName, L"wininit") || 
		wcsstr(lpApplicationName, L"smss") || 
		wcsstr(lpApplicationName, L"winlogon"))
	{
		return FALSE;
	}
	
	if(HasExportedFunction(lpApplicationName, "IsSandboxedProcess") && HasExportedFunction(lpApplicationName, "GetHandleVerifier") && !HasExportedFunction(lpApplicationName, "g_originals")){
		return TRUE;
	}	

	return FALSE;
}

BOOL
WINAPI
CreateProcessInternalW(IN HANDLE hUserToken,
                       IN LPCWSTR lpApplicationName,
                       IN LPWSTR lpCommandLine,
                       IN LPSECURITY_ATTRIBUTES lpProcessAttributes,
                       IN LPSECURITY_ATTRIBUTES lpThreadAttributes,
                       IN BOOL bInheritHandles,
                       IN DWORD dwCreationFlags,
                       IN LPVOID lpEnvironment,
                       IN LPCWSTR lpCurrentDirectory,
                       IN LPSTARTUPINFOW lpStartupInfo,
                       IN LPPROCESS_INFORMATION lpProcessInformation,
                       OUT PHANDLE hNewToken)
{
    HMODULE hKernel32;

    hKernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!hKernel32)
        return FALSE;

    /* Obtém o endereço original da função */
    CreateProcessInternalWNative = (PFN_CreateProcessInternalW)
        GetProcAddress(hKernel32, "CreateProcessInternalWNative");

    /* Chama a função original */
    if (CreateProcessInternalWNative)
    {
		/* work around problems hooking our ntdll exports. */
		if(lpApplicationName){
			if (CheckIsChromiumBasedExe(lpApplicationName) && wcsstr(lpCommandLine, L"-enable-sandbox") == NULL)
			{
				LPWSTR new_command_line;

				new_command_line = RtlAllocateHeap(RtlProcessHeap(), 0,
					sizeof(WCHAR) * (wcslen(lpCommandLine) + wcslen(nosandboxW) + 1));

				if (!new_command_line) return FALSE;

				wcscpy(new_command_line, lpCommandLine);
				wcscat(new_command_line, nosandboxW);

				if (lpCommandLine != lpCommandLine){
					RtlFreeHeap( GetProcessHeap(), 0, lpCommandLine );
				}
				lpCommandLine = new_command_line;
				
				// //"Hack" to make Chrome work on XP/2003, because new versions create a stack with initial size below than 256kb - Still needed by Visual Code 1.53 		
				// if(ImageInformation.CommittedStackSize <= 256 * 1024)
				// {
	// #if defined(_X86_)				
					// ImageInformation.CommittedStackSize = 512 * 1024;
	// #else
					// ImageInformation.CommittedStackSize = 768 * 1024;
	// #endif	
				// }					
			}		
		}				
		
        return CreateProcessInternalWNative(
            hUserToken,
            lpApplicationName,
            lpCommandLine,
            lpProcessAttributes,
            lpThreadAttributes,
            bInheritHandles,
            dwCreationFlags,
            lpEnvironment,
            lpCurrentDirectory,
            lpStartupInfo,
            lpProcessInformation,
            hNewToken
        );
	}
	
	return FALSE;
}

BOOL WINAPI CreateProcessA(
    LPCSTR lpApplicationName,
    LPSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCSTR lpCurrentDirectory,
    LPSTARTUPINFOA lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation
)
{
    HMODULE hKernel32;

    hKernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!hKernel32)
        return FALSE;

    /* Obtém o endereço original da função */
    CreateProcessANative = (PFN_CreateProcessA)
        GetProcAddress(hKernel32, "CreateProcessANative");
		
    /* aqui chamamos o hook (poderia chamar CreateProcessANative diretamente) */
	if(CreateProcessANative){
		return CreateProcessANative(
			lpApplicationName,
			lpCommandLine,
			lpProcessAttributes,
			lpThreadAttributes,
			bInheritHandles,
			dwCreationFlags,
			lpEnvironment,
			lpCurrentDirectory,
			lpStartupInfo,
			lpProcessInformation
		);
	}
	
	return FALSE;
}

BOOL WINAPI CreateProcessW(
    LPCWSTR lpApplicationName,
    LPWSTR lpCommandLine,
    LPSECURITY_ATTRIBUTES lpProcessAttributes,
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    BOOL bInheritHandles,
    DWORD dwCreationFlags,
    LPVOID lpEnvironment,
    LPCWSTR lpCurrentDirectory,
    LPSTARTUPINFOW lpStartupInfo,
    LPPROCESS_INFORMATION lpProcessInformation
)
{
    HMODULE hKernel32;

    hKernel32 = GetModuleHandleW(L"kernel32.dll");
    if (!hKernel32)
        return FALSE;

    /* Obtém o endereço original da função */
    CreateProcessWNative = (PFN_CreateProcessW)
        GetProcAddress(hKernel32, "CreateProcessWNative");
		
    /* aqui chamamos o hook (poderia chamar CreateProcessWNative diretamente) */
	if(CreateProcessWNative){
		/* work around problems hooking our ntdll exports. */
		if(lpApplicationName){
			if (CheckIsChromiumBasedExe(lpApplicationName) && wcsstr(lpCommandLine, L"-enable-sandbox") == NULL)
			{
				LPWSTR new_command_line;

				new_command_line = RtlAllocateHeap(RtlProcessHeap(), 0,
					sizeof(WCHAR) * (wcslen(lpCommandLine) + wcslen(nosandboxW) + 1));

				if (!new_command_line) return FALSE;

				wcscpy(new_command_line, lpCommandLine);
				wcscat(new_command_line, nosandboxW);

				if (lpCommandLine != lpCommandLine){
					RtlFreeHeap( GetProcessHeap(), 0, lpCommandLine );
				}
				lpCommandLine = new_command_line;
				
				// //"Hack" to make Chrome work on XP/2003, because new versions create a stack with initial size below than 256kb - Still needed by Visual Code 1.53 		
				// if(ImageInformation.CommittedStackSize <= 256 * 1024)
				// {
	// #if defined(_X86_)				
					// ImageInformation.CommittedStackSize = 512 * 1024;
	// #else
					// ImageInformation.CommittedStackSize = 768 * 1024;
	// #endif	
				// }					
			}		
		}			
		
		return CreateProcessWNative(
			lpApplicationName,
			lpCommandLine,
			lpProcessAttributes,
			lpThreadAttributes,
			bInheritHandles,
			dwCreationFlags,
			lpEnvironment,
			lpCurrentDirectory,
			lpStartupInfo,
			lpProcessInformation
		);
	}
	
	return FALSE;
}