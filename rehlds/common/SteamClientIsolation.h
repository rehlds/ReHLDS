/*
 *
 *    This program is free software; you can redistribute it and/or modify it
 *    under the terms of the GNU General Public License as published by the
 *    Free Software Foundation; either version 2 of the License, or (at
 *    your option) any later version.
 *
 *    This program is distributed in the hope that it will be useful, but
 *    WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *    General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with this program; if not, write to the Free Software Foundation,
 *    Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 *    In addition, as a special exception, the author gives permission to
 *    link the code of this program with the Half-Life Game Engine ("HL
 *    Engine") and Modified Game Libraries ("MODs") developed by Valve,
 *    L.L.C ("Valve").  You must obey the GNU General Public License in all
 *    respects for all of the code used other than the HL Engine and MODs
 *    from Valve.  If you modify this file, you may extend this exception
 *    to your version of the file, but you are not obligated to do so.  If
 *    you do not wish to do so, delete this exception statement from your
 *    version.
 *
 */

#pragma once

#ifdef _WIN32

#include <windows.h>
#include <string.h>
#include <stdio.h>

// While a Steam client is running, steam_api.dll loads the client's steamclient.dll by the full path from
// HKCU\Software\Valve\Steam\ActiveProcess\SteamClientDll, even when the server folder has its own steamclient.dll
// (both end up in the process). The client's build may not match the server's tier0_s.dll / vstdlib_s.dll
// ("entry point not found") or may need DLLs the server does not have (SDL3), and the server fails to start.
//
// CSteamClientIsolation hides HKCU from steam_api for the duration of SteamGameServer_Init: HKCU is mapped
// (for this process only, RegOverridePredefKey) to an empty volatile key, so steam_api sees no running client and
// takes the steamclient.dll next to the executable. Nothing is changed for other processes or for the Steam client.
// Active only when the server folder has steamclient.dll; -nolocalsteamclient restores the vanilla behaviour.
//
// The backing key is created with a name unique to this invocation (PID + tick + counter) under a shared volatile
// container, so two HLDS/HLTV processes under the same Windows account never share it. RegCreateKeyExA opens an
// existing key and ignores REG_OPTION_VOLATILE in that case, so the leaf must come back as REG_CREATED_NEW_KEY; a
// key this invocation did not create is never adopted and never deleted. Teardown restores HKCU first and checks
// the returned status; the key is deleted (through a handle opened against the real hive, so the right key is hit
// regardless of the override) only when the restore actually succeeded. If the restore fails, HKCU is still mapped
// to the key, so the key is left in place (it is volatile and goes away on logoff) rather than deleted out from
// under the still-running process, and the failing LSTATUS is logged.
class CSteamClientIsolation
{
public:
	explicit CSteamClientIsolation(bool enabled) : m_hContainer(nullptr), m_hKey(nullptr), m_overridden(false)
	{
		m_subKey[0] = '\0';

		if (!enabled || !HasLocalSteamClient())
			return;

		// Open/create the container under the *real* HKCU and keep the handle: it keeps referring to the real
		// registry location even after HKCU is overridden below, so the leaf can always be deleted through it.
		if (RegCreateKeyExA(HKEY_CURRENT_USER, CONTAINER_KEY, 0, nullptr, REG_OPTION_VOLATILE, KEY_READ | KEY_CREATE_SUB_KEY, nullptr, &m_hContainer, nullptr) != ERROR_SUCCESS)
		{
			m_hContainer = nullptr;
			return;
		}

		// Create a leaf whose name is unique to this invocation. Require REG_CREATED_NEW_KEY: if the name is
		// somehow already taken (e.g. a crashed run of a reused PID left a volatile key), do not touch it, just
		// pick another name. The retry count is a safety net for an essentially impossible collision.
		HKEY hKey = nullptr;
		for (int attempt = 0; attempt < 8; ++attempt)
		{
			MakeUniqueName(m_subKey, sizeof(m_subKey), attempt);

			DWORD disposition = 0;
			if (RegCreateKeyExA(m_hContainer, m_subKey, 0, nullptr, REG_OPTION_VOLATILE, KEY_READ, nullptr, &hKey, &disposition) != ERROR_SUCCESS)
			{
				hKey = nullptr;
				m_subKey[0] = '\0';
				continue;
			}

			if (disposition != REG_CREATED_NEW_KEY)
			{
				RegCloseKey(hKey); // belongs to someone else; never adopt or delete a key we did not create
				hKey = nullptr;
				m_subKey[0] = '\0';
				continue;
			}

			break;
		}

		if (!hKey)
		{
			RegCloseKey(m_hContainer);
			m_hContainer = nullptr;
			return;
		}

		LSTATUS overrideStatus = RegOverridePredefKey(HKEY_CURRENT_USER, hKey);
		if (overrideStatus != ERROR_SUCCESS)
		{
			// Setup failed after we created the key: clean up our own key (volatile keys otherwise linger until
			// logoff) and give up. The override never took effect, so HKCU is still the real hive here and the
			// delete through the container handle is safe.
			Log("RegOverridePredefKey(set) failed", overrideStatus);
			RegCloseKey(hKey);
			RegDeleteKeyA(m_hContainer, m_subKey);
			RegCloseKey(m_hContainer);
			m_hContainer = nullptr;
			m_subKey[0] = '\0';
			return;
		}

		m_hKey = hKey;
		m_overridden = true;
	}

	~CSteamClientIsolation()
	{
		if (!m_hContainer)
			return;

		// Restore the real HKCU and check the result. This object is scoped to SteamGameServer_Init, after which
		// the server keeps running, so the restore state decides whether deleting the key is safe. The contract of
		// RegOverridePredefKey does not guarantee restoration on error, so never assume it succeeded.
		bool restored = true;
		if (m_overridden)
		{
			LSTATUS restoreStatus = RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
			if (restoreStatus != ERROR_SUCCESS)
			{
				restored = false;
				Log("RegOverridePredefKey(restore) failed; leaving the isolation key in place as HKCU", restoreStatus);
			}
		}

		if (m_hKey)
			RegCloseKey(m_hKey);

		// Delete our own leaf ONLY if HKCU was actually restored. If the restore failed, HKCU is still mapped to
		// this key, and deleting it would leave every later HKCU lookup in the running process hitting a key marked
		// for deletion instead of the real hive (a real per-user Steam setting could then read as missing). In that
		// case the key is left as is: it is volatile and is removed when the hive unloads / on logoff. When we do
		// delete, it goes through the container handle resolved against the real hive, so the right key is hit
		// regardless of the override state. The sandbox is read-only by design (steam_api only reads it, nothing
		// writes under it), so the leaf never gains subkeys and this single-key RegDeleteKeyA always removes it --
		// no need for RegDeleteTree, which would add a Vista+ (_WIN32_WINNT >= 0x0600) dependency.
		if (restored && m_subKey[0])
			RegDeleteKeyA(m_hContainer, m_subKey);

		RegCloseKey(m_hContainer);
	}

	bool IsActive() const { return m_overridden; }

private:
	CSteamClientIsolation(const CSteamClientIsolation &) = delete;
	CSteamClientIsolation &operator=(const CSteamClientIsolation &) = delete;

	static bool HasLocalSteamClient()
	{
		char path[MAX_PATH];
		DWORD len = GetModuleFileNameA(nullptr, path, sizeof(path));
		if (len == 0 || len >= sizeof(path))
			return false;

		char *slash = strrchr(path, '\\');
		if (!slash)
			return false;

		const char steamClient[] = "steamclient.dll";
		if ((size_t)(slash + 1 - path) + sizeof(steamClient) > sizeof(path))
			return false;

		strcpy(slash + 1, steamClient);
		return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
	}

	// Unique per invocation: PID separates processes, the tick count separates runs that reuse a PID, and the
	// process-wide counter separates isolations within one process; the attempt index breaks a name on retry.
	static void MakeUniqueName(char *buf, size_t size, int attempt)
	{
		static volatile LONG s_counter = 0;
		LONG seq = InterlockedIncrement(&s_counter);

		_snprintf(buf, size, "%lu-%lu-%ld-%d", (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount(), (long)seq, attempt);
		buf[size - 1] = '\0';
	}

	// Registry functions return their LSTATUS directly and do not reliably set GetLastError(), so log the status.
	static void Log(const char *what, LSTATUS status)
	{
		char msg[256];
		_snprintf(msg, sizeof(msg), "CSteamClientIsolation: %s (status %ld)\n", what, (long)status);
		msg[sizeof(msg) - 1] = '\0';
		OutputDebugStringA(msg);
	}

	static constexpr const char *CONTAINER_KEY = "Software\\ReHLDS\\SteamClientIsolation";

	HKEY m_hContainer;    // handle to the container under the real HKCU (deletion path, override-independent)
	HKEY m_hKey;          // the volatile isolation key HKCU is mapped to
	bool m_overridden;    // RegOverridePredefKey is in effect and must be restored
	char m_subKey[64];    // unique leaf name of this invocation's key, relative to m_hContainer
};

#endif // _WIN32
