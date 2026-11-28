#include "tokenStore.h"

#include <climits>
#include <stdint.h>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <wincred.h>

#include "logger.h"

#pragma comment(lib, "Advapi32.lib")

namespace {

const wchar_t credentialUserName[] = L"refreshToken";

STM_ERROR toWide(const std::string& s, std::wstring& out)
{
	out.clear();
	if (s.empty()) {
		return STM_OK;
	}

	if (s.size() > static_cast<size_t>(INT_MAX)) {
		return STM_ERR_INVALID_ARG;
	}

	const int srcLen = static_cast<int>(s.size());
	const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), srcLen, nullptr, 0);
	if (len <= 0) {
		logger::error("Credential name is not valid UTF-8");

		return STM_ERR_INVALID_ARG;
	}

	out.resize(static_cast<size_t>(len));
	if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), srcLen, &out[0], len) != len) {
		logger::error("Failed to convert credential name: ", GetLastError());

		return STM_ERR_INVALID_ARG;
	}

	return STM_OK;
}

}

std::string tokenStore::credentialName(const std::string& clientId)
{
	return "SpotifyToMp3/" + clientId;
}

STM_ERROR tokenStore::readRefreshToken(const std::string& clientId, std::string& out)
{
	out.clear();
	if (clientId.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::wstring target;
	const STM_ERROR err = toWide(credentialName(clientId), target);
	if (err != STM_OK) {
		return err;
	}

	PCREDENTIALW cred = nullptr;
	if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &cred)) {
		const DWORD code = GetLastError();
		if (code == ERROR_NOT_FOUND) {
			return STM_ERR_NOT_FOUND;
		}

		logger::error("Failed to read credential ", credentialName(clientId), " from Credential Manager: ", code);

		return STM_ERR_IO;
	}

	if (cred->CredentialBlob != nullptr && cred->CredentialBlobSize > 0) {
		out.assign(reinterpret_cast<const char*>(cred->CredentialBlob), cred->CredentialBlobSize);
	}

	CredFree(cred);

	return out.empty() ? STM_ERR_NOT_FOUND : STM_OK;
}

STM_ERROR tokenStore::writeRefreshToken(const std::string& clientId, const std::string& token)
{
	if (clientId.empty() || token.empty() || token.size() > CRED_MAX_CREDENTIAL_BLOB_SIZE) {
		return STM_ERR_INVALID_ARG;
	}

	std::wstring target;
	const STM_ERROR err = toWide(credentialName(clientId), target);
	if (err != STM_OK) {
		return err;
	}

	std::wstring userName = credentialUserName;
	std::vector<uint8_t> blob(token.begin(), token.end());

	CREDENTIALW cred = {};
	cred.Type = CRED_TYPE_GENERIC;
	cred.TargetName = &target[0];
	cred.UserName = &userName[0];
	cred.CredentialBlobSize = static_cast<DWORD>(blob.size());
	cred.CredentialBlob = blob.data();
	cred.Persist = CRED_PERSIST_LOCAL_MACHINE;	// this machine only, does not roam with the profile

	const BOOL written = CredWriteW(&cred, 0);
	const DWORD code = GetLastError();
	SecureZeroMemory(blob.data(), blob.size());
	if (!written) {
		logger::error("Failed to write credential ", credentialName(clientId), " to Credential Manager: ", code);

		return STM_ERR_IO;
	}

	return STM_OK;
}
