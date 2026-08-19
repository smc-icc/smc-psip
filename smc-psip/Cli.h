/*
 * Local CLI for AI agents: smc-psip.exe cli <command>
 * Talks to the running GUI over a named pipe and prints one JSON object.
 */

#pragma once

#ifndef Cli_h
#define Cli_h

bool CliIsCommandLine(LPCTSTR cmd);
int CliClientMain(LPCTSTR cmd);
void CliServerStart();
void CliServerStop();
CStringA CliExecute(const CString& cmdline);

#define SMC_PSIP_CLI_PIPE _T("\\\\.\\pipe\\smc-psip-cli")

struct CliJob {
	CString request;
	CStringA response;
};

#endif
