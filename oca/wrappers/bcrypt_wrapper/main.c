/*
 * Copyright 2009 Henri Verbeet for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 *
 */

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
//#include "ntsecapi.h"
#include "wincrypt.h"
#include "wine/winternl.h"
#include "bcrypt.h"
#include "assert.h"

#include "bcrypt_internal.h"

#include "wine/debug.h"
#include "wine/heap.h"

#define SIZE_MAX 0xFFFFFFFF
#define kMaxHashLength 512/8

WINE_DEFAULT_DEBUG_CHANNEL(bcrypt);

#define KXCRYP_IS_PREDEFINED_ALG_HANDLE(AlgHandle) \
	(((ULONG_PTR) AlgHandle & 1) && !(((ULONG_PTR) AlgHandle) & ~0xFFF1))
	
// extended CNG algorithm IDs
#define BCRYPT_ECDSA_ALGORITHM					L"ECDSA"
#define BCRYPT_CHACHA20_POLY1305_ALGORITHM		L"CHACHA20_POLY1305"	

#define BCRYPT_AES_CMAC_ALGORITHM L"AES-CMAC"
#define BCRYPT_ECDH_ALGORITHM L"ECDH"

#define BCRYPT_KDF_RAW_SECRET L"TRUNCATE"
#define BCRYPT_KDF_HKDF L"HKDF"
#define BCRYPT_AES_GMAC_ALGORITHM   L"AES-GMAC"
#define BCRYPT_3DES_112_ALGORITHM   L"3DES_112"
#define BCRYPT_DH_ALGORITHM         L"DH"
#define BCRYPT_ECDH_P521_ALGORITHM  L"ECDH_P521"

#define KXCRYP_MAX_PREDEFINED_ALG_HANDLE_INDEX 0x31
#define KXCRYP_PREDEFINED_ALG_HANDLE_TO_INDEX(AlgHandle) ((ULONG) ((ULONG_PTR) AlgHandle >> 4))

#define SafeBCryptCloseAlgorithmProvider(Provider) \
	do { \
		if (Provider) { \
			NTSTATUS SafeBCryptCloseAlgorithmProviderStatus; \
			SafeBCryptCloseAlgorithmProviderStatus = BCryptCloseAlgorithmProvider((Provider), 0); \
			assert (NT_SUCCESS(SafeBCryptCloseAlgorithmProviderStatus)); \
			(Provider) = NULL; \
		} \
	} while (0)
		
#define NT_SUCCESS(status)(status >= 0)	

typedef BCRYPT_KEY_HANDLE *PBCRYPT_KEY_HANDLE;

static BCRYPT_ALG_HANDLE CachedHandles[KXCRYP_MAX_PREDEFINED_ALG_HANDLE_INDEX + 1] = {0};


VOID CleanupCachedPredefinedHandles(
	VOID)
{
	ULONG Index;

	for (Index = 0; Index < ARRAYSIZE(CachedHandles); ++Index) {
		SafeBCryptCloseAlgorithmProvider(CachedHandles[Index]);
	}
}

//
// Returns a BCRYPT_ALG_HANDLE for use with the Win7 CNG-API.
// The input handle may be a predefined algorithm handle (feature introduced
// in Windows 10), which is a BCRYPT_*_ALG_HANDLE constant.
//
// When this function fails, it returns NULL if the input handle was a predefined
// handle. This is because Win7 BCrypt functions will cause an access violation
// if you give it a Win10-style predefined handle, but NULL will just cause them
// to return an error code.
//
static BCRYPT_ALG_HANDLE MapPredefinedAlgorithmHandle(
	IN	BCRYPT_ALG_HANDLE	AlgHandle)
{
	NTSTATUS Status;
	ULONG AlgIndex;
	BCRYPT_ALG_HANDLE NewAlgHandle;

	typedef struct _TRIPLE_ALGID_CHAIN_FLAGS{
		PCWSTR	AlgId;
		PCWSTR	ChainingMode;
		ULONG	Flags;
	}TRIPLE_ALGID_CHAIN_FLAGS, *PTRIPLE_ALGID_CHAIN_FLAGS;

	static const TRIPLE_ALGID_CHAIN_FLAGS AlgorithmParameters[] = {
		{BCRYPT_MD2_ALGORITHM},
		{BCRYPT_MD4_ALGORITHM},
		{BCRYPT_MD5_ALGORITHM},
		{BCRYPT_SHA1_ALGORITHM},
		{BCRYPT_SHA256_ALGORITHM},
		{BCRYPT_SHA384_ALGORITHM},
		{BCRYPT_SHA512_ALGORITHM},
		{BCRYPT_RC4_ALGORITHM},
		{BCRYPT_RNG_ALGORITHM},
		{BCRYPT_MD5_ALGORITHM,				NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_SHA1_ALGORITHM,				NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_SHA256_ALGORITHM,			NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_SHA384_ALGORITHM,			NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_SHA512_ALGORITHM,			NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_RSA_ALGORITHM},
		{BCRYPT_ECDSA_ALGORITHM},
		{BCRYPT_AES_CMAC_ALGORITHM},
		{BCRYPT_AES_GMAC_ALGORITHM},
		{BCRYPT_MD2_ALGORITHM,				NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_MD4_ALGORITHM,				NULL,					BCRYPT_ALG_HANDLE_HMAC_FLAG},
		{BCRYPT_3DES_ALGORITHM,				BCRYPT_CHAIN_MODE_CBC},
		{BCRYPT_3DES_ALGORITHM,				BCRYPT_CHAIN_MODE_ECB},
		{BCRYPT_3DES_ALGORITHM,				BCRYPT_CHAIN_MODE_CFB},
		{BCRYPT_3DES_112_ALGORITHM,			BCRYPT_CHAIN_MODE_CBC},
		{BCRYPT_3DES_112_ALGORITHM,			BCRYPT_CHAIN_MODE_ECB},
		{BCRYPT_3DES_112_ALGORITHM,			BCRYPT_CHAIN_MODE_CFB},
		{BCRYPT_AES_ALGORITHM,				BCRYPT_CHAIN_MODE_CBC},
		{BCRYPT_AES_ALGORITHM,				BCRYPT_CHAIN_MODE_ECB},
		{BCRYPT_AES_ALGORITHM,				BCRYPT_CHAIN_MODE_CFB},
		{BCRYPT_AES_ALGORITHM,				BCRYPT_CHAIN_MODE_CCM},
		{BCRYPT_AES_ALGORITHM,				BCRYPT_CHAIN_MODE_GCM},
		{BCRYPT_DES_ALGORITHM,				BCRYPT_CHAIN_MODE_CBC},
		{BCRYPT_DES_ALGORITHM				BCRYPT_CHAIN_MODE_ECB},
		{BCRYPT_DES_ALGORITHM,				BCRYPT_CHAIN_MODE_CFB},
		{NULL},
		{NULL},
		{NULL},
		{NULL},
		{NULL},
		{NULL},
		{BCRYPT_DH_ALGORITHM},
		{BCRYPT_ECDH_ALGORITHM},
		{BCRYPT_ECDH_P256_ALGORITHM},
		{BCRYPT_ECDH_P384_ALGORITHM},
		{BCRYPT_ECDH_P521_ALGORITHM},
		{BCRYPT_DSA_ALGORITHM},
		{BCRYPT_ECDSA_P256_ALGORITHM},
		{BCRYPT_ECDSA_P384_ALGORITHM},
		{BCRYPT_ECDSA_P521_ALGORITHM},
		{BCRYPT_RSA_SIGN_ALGORITHM},
	};

	C_ASSERT (ARRAYSIZE(AlgorithmParameters) == ARRAYSIZE(CachedHandles));
	
	if (!KXCRYP_IS_PREDEFINED_ALG_HANDLE(AlgHandle)) {
		return AlgHandle;
	}

	AlgIndex = KXCRYP_PREDEFINED_ALG_HANDLE_TO_INDEX(AlgHandle);

	if (AlgIndex >= ARRAYSIZE(CachedHandles)) {
		// Unsupported or nonexistent predefined handle
		//KexDebugCheckpoint();
		return NULL;
	}

	if (AlgorithmParameters[AlgIndex].AlgId == NULL) {
		// Unsupported or nonexistent predefined handle
		//KexDebugCheckpoint();
		return NULL;
	}

	if (CachedHandles[AlgIndex] != NULL) {
		return CachedHandles[AlgIndex];
	}

	//
	// We haven't yet opened a cached handle for this algorithm.
	//

	Status = BCryptOpenAlgorithmProvider(
		&NewAlgHandle,
		AlgorithmParameters[AlgIndex].AlgId,
		MS_PRIMITIVE_PROVIDER,
		AlgorithmParameters[AlgIndex].Flags);

	assert (NT_SUCCESS(Status));

	if (!NT_SUCCESS(Status)) {
		//KexDebugCheckpoint();
		return NULL;
	}

	//
	// Some predefined algorithm handles for block ciphers specify a chaining mode.
	// If so, set it now.
	//

	if (AlgorithmParameters[AlgIndex].ChainingMode) {
		PCWSTR ChainingMode;
		ULONG ChainingModeCb;

		ChainingMode = AlgorithmParameters[AlgIndex].ChainingMode;
		ChainingModeCb = (ULONG) (wcslen(ChainingMode) + 1) * sizeof(WCHAR);

		Status = BCryptSetProperty(
			NewAlgHandle,
			BCRYPT_CHAINING_MODE,
			(PBYTE) ChainingMode,
			ChainingModeCb,
			0);

		if (!NT_SUCCESS(Status)) {
			//KexDebugCheckpoint();
			SafeBCryptCloseAlgorithmProvider(NewAlgHandle);
			return AlgHandle;
		}
	}

	//
	// Atomically cache the algorithm handle.
	// If another thread wrote it first, clean up ours.
	//

	if (InterlockedCompareExchangePointer(&CachedHandles[AlgIndex], NewAlgHandle, NULL) != NULL) {
		SafeBCryptCloseAlgorithmProvider(NewAlgHandle);
	}

	assert (CachedHandles[AlgIndex] != NULL);
	return CachedHandles[AlgIndex];
}


static int StringCompareIgnoreCaseByAscii(const char* string1, const char* string2, size_t count)
{
    wchar_t f, l;
    int result = 0;

    if (count)
    {
        /* validation section */
        do {
            f = towlower(*string1);
            l = towlower(*string2);
            string1++;
            string2++;
        } while ((--count) && f && (f == l));

        result = (int)(f - l);
    }

    return result;
}

VOID
WINAPI
BCryptFree(
    _In_ PVOID   pvBuffer)
{
	RtlFreeHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, pvBuffer);
}

NTSTATUS 
WINAPI 
BCryptCreateHashInternal( 
    BCRYPT_ALG_HANDLE hAlgorithm, 
    BCRYPT_HASH_HANDLE *phHash, 
    UCHAR *pbHashObject, 
    ULONG cbHashObject,
    UCHAR *pbSecret, 
    ULONG cbSecret,
    ULONG dwFlags 
)
{
	ULONG Unused;
	NTSTATUS Status;
	if (pbHashObject == NULL && cbHashObject == 0) {
		// FIX: BCryptCreateHash of Windows Vista does not support this parameter. .NET Core 6 relies on it.
		Status = BCryptGetProperty(hAlgorithm, L"ObjectLength", (PUCHAR)&cbHashObject, 4, &Unused, 0);
		if (Status != 0) 
			return Status;
		// Try allocating required memory.
		// FIXME: Memory leak occours when this memory management feature is used (matches Vista extended kernel). On a future One-Core-API version bcrypt.dll will be replaced with Windows 8 by making modern ksecdd.sys run side-by-side with 5456.5's ksecdd.sys.
		pbHashObject = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, cbHashObject);
	}
	return BCryptCreateHash(MapPredefinedAlgorithmHandle(hAlgorithm), phHash, pbHashObject, cbHashObject, pbSecret, cbSecret, dwFlags);
}

NTSTATUS WINAPI BCryptHash(BCRYPT_ALG_HANDLE hAlgorithm, PUCHAR pbSecret, ULONG cbSecret, PUCHAR pbInput, 
                    ULONG cbInput, PUCHAR pbOutput, ULONG cbOutput)
{
   BCRYPT_HASH_HANDLE hHash;
   NTSTATUS Status;
   PUCHAR pbHashObject;
   ULONG cbHashObject;
   ULONG ResultLength;
   
   BCryptGetProperty(hAlgorithm, L"ObjectLength", NULL, 0, &ResultLength, 0);
   
   cbHashObject = ResultLength;
   
   pbHashObject = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, cbHashObject);
   
   if(!pbHashObject)
	   return STATUS_NO_MEMORY;
   
   Status = BCryptGetProperty(hAlgorithm, L"ObjectLength", pbHashObject, cbHashObject, &ResultLength, 0);
   
   if(Status < STATUS_SUCCESS)
	    goto ReturnAndDeallocate;

   Status = BCryptCreateHashInternal(hAlgorithm, &hHash, pbHashObject, cbHashObject, pbSecret, cbSecret, 0);

   if(Status < STATUS_SUCCESS)
	   goto ReturnAndDeallocate;

   Status = BCryptHashData(hHash, pbInput, cbInput, 0);   
   
   if(Status < STATUS_SUCCESS)
	   goto DestroyAndReturn;
   
   Status = BCryptFinishHash(hHash, pbOutput, cbOutput, 0);   
   
   if(Status < STATUS_SUCCESS)
	   goto DestroyAndReturn;   
   
  DestroyAndReturn:
     BCryptDestroyHash(hHash);
  ReturnAndDeallocate:
     RtlFreeHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, pbHashObject);
     return Status;
}

NTSTATUS
WINAPI
BCryptDeriveKeyPBKDF2(
   _In_                                 BCRYPT_ALG_HANDLE   hPrf,
   _In_reads_bytes_opt_( cbPassword )   PUCHAR              pbPassword,
   _In_                                 ULONG               cbPassword,
   _In_reads_bytes_opt_( cbSalt )       PUCHAR              pbSalt,
   _In_                                 ULONG               cbSalt,
   _In_                                 ULONGLONG           cIterations,
   _Out_writes_bytes_( cbDerivedKey )   PUCHAR              pbDerivedKey,
   _In_                                 ULONG               cbDerivedKey,
   _In_                                 ULONG               dwFlags
)
{
	UCHAR* aSalt, *obuf; // Update this, use variable digest length obtained from BCryptGetProperty call
	UCHAR* d1, *d2;
	ULONG i, j;
	ULONG count, ResultLength;
	size_t r;
	DWORD DigestLength;
	//BCRYPT_HASH_HANDLE hHash;
	NTSTATUS Status = STATUS_SUCCESS;

	if (cIterations < 1 || cbDerivedKey == 0 || !hPrf)
		return STATUS_INVALID_PARAMETER;
	if (cbSalt == 0 || cbSalt > SIZE_MAX - 4)
		return STATUS_INVALID_PARAMETER;
	
	Status = BCryptGetProperty(hPrf, L"HashDigestLength", (PUCHAR)&DigestLength, sizeof(DWORD), &ResultLength, 0);
	if(Status < STATUS_SUCCESS)
		return Status;
	
	
	if ((aSalt = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, cbSalt + 4)) == NULL)
		return STATUS_NO_MEMORY;
	
	if ((obuf = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, DigestLength)) == NULL)
	{
		BCryptFree(aSalt); // undocumented function exported from BCrypt - basically a wrapper for RtlFreeHeap with flags = 0 and PEB heap
		return STATUS_NO_MEMORY;
	}
	
	if ((d1 = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, DigestLength)) == NULL)
	{
		BCryptFree(aSalt);
		BCryptFree(obuf);
		return STATUS_NO_MEMORY;
	}

	if ((d2 = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, DigestLength)) == NULL)
	{
		BCryptFree(aSalt);
		BCryptFree(obuf);
		BCryptFree(d1);
		return STATUS_NO_MEMORY;
	}	

	memcpy(aSalt, pbSalt, cbSalt);

	for (count = 1; cbDerivedKey > 0; count++) {
		aSalt[cbSalt + 0] = (count >> 24) & 0xff;
		aSalt[cbSalt + 1] = (count >> 16) & 0xff;
		aSalt[cbSalt + 2] = (count >> 8) & 0xff;
		aSalt[cbSalt + 3] = count & 0xff;
		Status = BCryptHash(hPrf, (PUCHAR)pbPassword, cbPassword, aSalt, cbSalt + 4, d1, DigestLength);
		if (Status < STATUS_SUCCESS)
			goto FreeMemory;
		memcpy(obuf, d1, DigestLength);

		for (i = 1; i < cIterations; i++) {
			Status = BCryptHash(hPrf, (PUCHAR)pbPassword, cbPassword, d1, DigestLength, d2, DigestLength);
		if (Status < STATUS_SUCCESS)
			goto FreeMemory;			
			memcpy(d1, d2, DigestLength);
			for (j = 0; j < DigestLength; j++)
				obuf[j] ^= d1[j];
		}

		r = min(cbDerivedKey, DigestLength);
		memcpy(pbDerivedKey, obuf, r);
		pbDerivedKey += r;
		cbDerivedKey -= r;
	};
	
FreeMemory:	
	memset(aSalt, 0, cbSalt + 4);
	BCryptFree(aSalt);
	memset(d1, 0, DigestLength);
	BCryptFree(d1);
	memset(d2, 0, DigestLength);
    BCryptFree(d2);
	memset(obuf, 0, DigestLength);
	BCryptFree(obuf);
	
	return Status;
}

NTSTATUS
WINAPI
BCryptDeriveKeyCapi(
    _In_                            BCRYPT_HASH_HANDLE  hHash,
    _In_opt_                        BCRYPT_ALG_HANDLE   hTargetAlg,
    _Out_writes_bytes_( cbDerivedKey )    PUCHAR              pbDerivedKey,
    _In_                            ULONG               cbDerivedKey,
    _In_                            ULONG               dwFlags
)
{
    ULONG _cbResult = 0;
    DWORD _uHashLength = 0;
	UCHAR _Hash[kMaxHashLength * 2];
    int _Status;
    BOOLEAN checkHashLength;
	wchar_t szAlgorithmNameBuffer[4];
    UCHAR _FirstHash[kMaxHashLength];
    UCHAR _SecondHash[kMaxHashLength];
	BCRYPT_ALG_HANDLE hProvider;
	DWORD i;
	DWORD _cbHashObjectLength = 0;
	BCRYPT_HASH_HANDLE hHash2 = NULL;
	PUCHAR _pHashObjectBuffer;

    if (dwFlags != 0 || (pbDerivedKey == NULL && cbDerivedKey))
    {
        return STATUS_INVALID_PARAMETER;
    }


    _Status = BCryptGetProperty(hHash, BCRYPT_HASH_LENGTH, (PUCHAR)&_uHashLength, sizeof(_uHashLength), &_cbResult, 0);
    if (_Status < 0)
            return _Status;

    if (kMaxHashLength < _uHashLength || _uHashLength * 2 < cbDerivedKey)
    {
        return STATUS_INVALID_PARAMETER;
    }

        
    _Status = BCryptFinishHash(hHash, _Hash, _uHashLength, 0);
    if (_Status < 0)
        return _Status;

    checkHashLength = _uHashLength < cbDerivedKey;
        
    if (hTargetAlg && cbDerivedKey == 16 && _uHashLength < 32
        && BCryptGetProperty(hTargetAlg, BCRYPT_ALGORITHM_NAME, (PUCHAR)szAlgorithmNameBuffer, sizeof(szAlgorithmNameBuffer), &_cbResult, 0) >= 0
        && StringCompareIgnoreCaseByAscii((const char* )szAlgorithmNameBuffer, (const char* )L"AES", -1) == 0)
    {
        checkHashLength = TRUE;
    }

    if (!checkHashLength)
    {
        memcpy(pbDerivedKey, _Hash, cbDerivedKey);
        return STATUS_SUCCESS;
    }
		
    memset(_FirstHash, 0x36, sizeof(_FirstHash));
    memset(_SecondHash, 0x5C, sizeof(_SecondHash));

    for (i = 0; i != _uHashLength; ++i)
    {
        _FirstHash[i] ^= _Hash[i];
        _SecondHash[i] ^= _Hash[i];
    }
        
    _Status = BCryptGetProperty(hHash, BCRYPT_PROVIDER_HANDLE, (PUCHAR)&hProvider, sizeof(hProvider), &_cbResult, 0);
    if (_Status < 0)
        return _Status;
        
    _Status = BCryptGetProperty(hProvider, BCRYPT_OBJECT_LENGTH, (PUCHAR)&_cbHashObjectLength, sizeof(_cbHashObjectLength), &_cbResult, 0);
    if (_Status < 0)
        return _Status;

    _pHashObjectBuffer = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, _cbHashObjectLength);
    if (!_pHashObjectBuffer)
        return STATUS_NO_MEMORY;
        
    do
    {
        _Status = BCryptCreateHash(hProvider, &hHash2, _pHashObjectBuffer, _cbHashObjectLength, NULL, 0, 0);
        if (_Status < 0)
            break;

        _Status = BCryptHashData(hHash2, _FirstHash, sizeof(_FirstHash), 0);
        if (_Status < 0)
            break;

        _Status = BCryptFinishHash(hHash2, _Hash, _uHashLength, 0);
        if (_Status < 0)
            break;
        BCryptDestroyHash(hHash2);
        hHash2 = NULL;

        _Status = BCryptCreateHash(hProvider, &hHash2, _pHashObjectBuffer, _cbHashObjectLength, NULL, 0, 0);
        if (_Status < 0)
            break;

        _Status = BCryptHashData(hHash2, _SecondHash, sizeof(_SecondHash), 0);
        if (_Status < 0)
            break;

        _Status = BCryptFinishHash(hHash2, _Hash + _uHashLength, _uHashLength, 0);
        if (_Status < 0)
            break;

        memcpy(pbDerivedKey, _Hash, cbDerivedKey);
        _Status = STATUS_SUCCESS;

    } while (FALSE);

    if (hHash2)
        BCryptDestroyHash(hHash2);

    if (_pHashObjectBuffer)
        RtlFreeHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, _pHashObjectBuffer);
	
    return _Status;
}

NTSTATUS WINAPI BCryptKeyDerivation(
	BCRYPT_KEY_HANDLE handle,
	BCryptBufferDesc *params,
	PUCHAR derived_key,
	ULONG derived_size,
	PULONG result_length,
	ULONG flags) 
{
	return STATUS_NOT_IMPLEMENTED;
/*
	NTSTATUS Status;
	LPWSTR AlgorithmName;
	BCRYPT_ALG_HANDLE NewAlgorithm;
	DWORD TempSize;
	ULONGLONG IterCount = 10000;
	PVOID Salt;
	DWORD SaltSize;
	
	if (!handle || !params || !result_length)
		return STATUS_INVALID_PARAMETER;
	
	Status = BCryptGetProperty(handle, BCRYPT_ALGORITHM_NAME, NULL, 0, &TempSize, 0);
	if (!NT_SUCCESS(Status))
		return Status;
	
	AlgorithmName = (LPWSTR)malloc(TempSize);
	if (!AlgorithmName)
		return STATUS_OUT_OF_MEMORY;
	
	Status = BCryptGetProperty(handle, BCRYPT_ALGORITHM_NAME, AlgorithmName, TempSize, &TempSize, 0);
	if (!NT_SUCCESS(Status)) {
		free(AlgorithmName);
		return Status;
	}
	
	if (wcscmp(AlgorithmName, BCRYPT_PBKDF2_ALGORITHM) != 0) {
		ERR("BCryptKeyDerivation error: unimplemented algorithm %ws\n", AlgorithmName);
		free(AlgorithmName);
		return STATUS_NOT_IMPLEMENTED;
	}
	free(AlgorithmName);
	
	if (params->ulVersion != BCRYPTBUFFER_VERSION)
		return STATUS_INVALID_PARAMETER;
	
	for (int i = 0; i < params->cBuffers, i++) {
		PBCryptBuffer Buffer = &params->pBuffers[Index];
		switch (Buffer->BufferType) {
			case KDF_HASH_ALGORITHM:
				AlgorithmName = (LPWSTR)Buffer->pvBuffer;
				break;
			case KDF_SALT:
				Salt = Buffer->pvBuffer;
				SaltSize = Buffer->cbBuffer;
				break;
			case KDF_ITERATION_COUNT:
				IterCount = *((ULONGLONG*)Buffer->pvBuffer);
				break;
			default:
				ERR("BCryptKeyDerivation error: unimplemented property %i\n", Buffer->BufferType);
				break;
		}
	}
	
	Status = BCryptOpenAlgorithmProvider(
		&NewAlgorithm,
		AlgorithmType,
		NULL,
		BCRYPT_ALG_HANDLE_HMAC_FLAG);
	
	if (!NT_SUCCESS(Status))
		return Status;
	
	// ??? how do we derive key without getting the raw secret?
	Status = BCryptDeriveKeyPBKDF2(
		NewAlgorithm,
		Key->Data.Symmetric.Secret,
		Key->Data.Symmetric.SecretLength,
		Salt,
		SaltSize,
		IterCount,
		derived_key,
		derived_size,
		0);
	BCryptCloseAlgorithmProvider(&NewAlgorithm);
	return Status;
*/
}


NTSTATUS NTAPI BCryptGenRandomInternal(
	IN		BCRYPT_ALG_HANDLE	hAlgorithm,
	IN OUT	PUCHAR				pbBuffer,
	IN		ULONG				cbBuffer,
	IN		ULONG				dwFlags)
{
    if (dwFlags & ~(BCRYPT_RNG_USE_ENTROPY_IN_BUFFER | BCRYPT_USE_SYSTEM_PREFERRED_RNG))
        return STATUS_INVALID_PARAMETER;

    if (!pbBuffer)
        return STATUS_INVALID_PARAMETER;

    /*
     * Win10 BCRYPT_RNG_ALG_HANDLE (0x81) is a pseudo-handle, not a pointer.
     * Vista bcrypt.dll dereferences it and crashes with ACCESS_VIOLATION.
     * Also route BCRYPT_USE_SYSTEM_PREFERRED_RNG through RtlGenRandom so we
     * avoid Vista SystemPrng calling RegisterWaitForSingleObject, which
     * deadlocks on LdrpLoaderLock when invoked from DllMain (e.g. Steam).
     */
    if (dwFlags & BCRYPT_USE_SYSTEM_PREFERRED_RNG)
    {
        if (hAlgorithm != NULL)
            return STATUS_INVALID_PARAMETER;
        if (cbBuffer == 0)
            return STATUS_SUCCESS;
        return RtlGenRandom(pbBuffer, cbBuffer) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }

    if (hAlgorithm == BCRYPT_RNG_ALG_HANDLE)
    {
        if (cbBuffer == 0)
            return STATUS_SUCCESS;
        return RtlGenRandom(pbBuffer, cbBuffer) ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
    }

    if (((ULONG_PTR)hAlgorithm & 1) == 1)
        return STATUS_INVALID_HANDLE;

    return BCryptGenRandom(hAlgorithm, pbBuffer, cbBuffer, dwFlags);
}

NTSTATUS WINAPI BCryptGenerateKeyPairInternal(
	IN	BCRYPT_ALG_HANDLE		Algorithm,
	OUT	BCRYPT_KEY_HANDLE		*KeyHandle,
	IN	ULONG					KeyBits,
	IN	ULONG					Flags)
{
	return BCryptGenerateKeyPair(
		MapPredefinedAlgorithmHandle(Algorithm),
		KeyHandle,
		KeyBits,
		Flags);
}

NTSTATUS WINAPI BCryptGenerateSymmetricKeyInternal(
	IN	BCRYPT_ALG_HANDLE		Algorithm,
	OUT	PBCRYPT_KEY_HANDLE		KeyHandle,
	OUT	PUCHAR					KeyObject OPTIONAL,
	IN	ULONG					KeyObjectCb,
	IN	PUCHAR					Secret,
	IN	ULONG					SecretCb,
	IN	ULONG					Flags)
{
	return BCryptGenerateSymmetricKey(
		MapPredefinedAlgorithmHandle(Algorithm),
		KeyHandle,
		KeyObject,
		KeyObjectCb,
		Secret,
		SecretCb,
		Flags);
}

NTSTATUS WINAPI BCryptGetPropertyInternal(
	IN	BCRYPT_HANDLE			Object,
	IN	PCWSTR					Property,
	IN	PUCHAR					Buffer,
	IN	ULONG					BufferCb,
	OUT	PULONG					BufferOutCb,
	IN	ULONG					Flags)
{
	return BCryptGetProperty(
		MapPredefinedAlgorithmHandle(Object),
		Property,
		Buffer,
		BufferCb,
		BufferOutCb,
		Flags);
}

NTSTATUS WINAPI BCryptImportKeyInternal(
	IN	BCRYPT_ALG_HANDLE		Algorithm,
	IN	BCRYPT_KEY_HANDLE		ImportKey OPTIONAL,
	IN	PCWSTR					BlobType,
	OUT	PBCRYPT_KEY_HANDLE		KeyHandle,
	OUT	PUCHAR					KeyObject OPTIONAL,
	IN	ULONG					KeyObjectCb,
	IN	PUCHAR					Input,
	IN	ULONG					InputCb,
	IN	ULONG					Flags)
{
	return BCryptImportKey(
		MapPredefinedAlgorithmHandle(Algorithm),
		ImportKey,
		BlobType,
		KeyHandle,
		KeyObject,
		KeyObjectCb,
		Input,
		InputCb,
		Flags);
}

NTSTATUS WINAPI BCryptImportKeyPairInternal(
	IN	BCRYPT_ALG_HANDLE		Algorithm,
	IN	BCRYPT_KEY_HANDLE		ImportKey OPTIONAL,
	IN	PCWSTR					BlobType,
	OUT	PBCRYPT_KEY_HANDLE		KeyHandle,
	IN	PUCHAR					Input,
	IN	ULONG					InputCb,
	IN	ULONG					Flags)
{
	return BCryptImportKeyPair(
		MapPredefinedAlgorithmHandle(Algorithm),
		ImportKey,
		BlobType,
		KeyHandle,
		Input,
		InputCb,
		Flags);
}

NTSTATUS WINAPI BCryptSetPropertyInternal(
	IN	BCRYPT_HANDLE			Object,
	IN	PCWSTR					Property,
	IN	PUCHAR					Input,
	IN	ULONG					InputCb,
	IN	ULONG					Flags)
{
	if (KXCRYP_IS_PREDEFINED_ALG_HANDLE(Object)) {
		// Although BCryptSetProperty is supposed to fail when supplied a
		// predefined handle, the Win7 function will cause an access violation.
		// Catch predefined handles and return an appropriate status code.
		return STATUS_INVALID_HANDLE;
	}

	return BCryptSetProperty(
		Object,
		Property,
		Input,
		InputCb,
		Flags);
}

// NTSTATUS 
// WINAPI 
// BCryptGenerateSymmetricKeyInternal( 
    // BCRYPT_ALG_HANDLE hAlgorithm, 
    // BCRYPT_KEY_HANDLE *phHash, 
    // UCHAR *pbHashObject, 
    // ULONG cbHashObject,
    // UCHAR *pbSecret, 
    // ULONG cbSecret,
    // ULONG dwFlags 
// )
// {
    // ULONG Unused;
    // NTSTATUS Status;
    // if (pbHashObject == NULL && cbHashObject == 0) {
        // Status = BCryptGetProperty(hAlgorithm, L"ObjectLength", (PUCHAR)&cbHashObject, 4, &Unused, 0);
        // if (Status != 0) 
            // return Status;
        // pbHashObject = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, cbHashObject);
    // }
    // return BCryptGenerateSymmetricKeyNative(hAlgorithm, phHash, pbHashObject, cbHashObject, pbSecret, cbSecret, dwFlags);
// }

// NTSTATUS 
// WINAPI 
// BCryptDuplicateKeyInternal( 
    // BCRYPT_KEY_HANDLE hKey,
    // BCRYPT_KEY_HANDLE *phNewKey,
    // PUCHAR            pbKeyObject,
    // ULONG             cbKeyObject,
    // ULONG             dwFlags
// )
// {
    // ULONG Unused;
    // NTSTATUS Status;
    // if (pbKeyObject == NULL && cbKeyObject == 0) {
        // Status = BCryptGetProperty(hKey, L"ObjectLength", (PUCHAR)&cbKeyObject, 4, &Unused, 0);
        // if (Status != 0) 
            // return Status;
        // pbKeyObject = (PUCHAR)RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, cbKeyObject);
    // }
    // return BCryptDuplicateKeyNative(hKey, phNewKey, pbKeyObject, cbKeyObject, dwFlags);
// }