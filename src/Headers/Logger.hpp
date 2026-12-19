#pragma once

inline void* __cdecl operator new(size_t size, void* location)
{
	UNREFERENCED_PARAMETER(size);
	return location;
}

namespace LoggerNT
{
	/// <summary>
	/// The configuration of the logging system.
	/// </summary>
	inline LoggerConfig Config = { };

	/// <summary>
	/// Whether this class has been setup or not.
	/// </summary>
	inline BOOLEAN IsSetup = FALSE;

	/// <summary>
	/// The synchronization spin lock for the providers list.
	/// </summary>
	inline KSPIN_LOCK ProvidersLock = { };

	/// <summary>
	/// The list of providers currently used by this logger.
	/// </summary>
	inline ILogProvider* Providers[16] = { };

	/// <summary>
	/// The number of entries in the list of providers.
	/// </summary>
	inline LONG NumberOfProviders = 0;

	/// <summary>
	/// Serializes provider delivery so a blocking provider (such as file I/O)
	/// runs at PASSIVE_LEVEL outside every spin lock.
	/// </summary>
	inline KMUTEX ProviderMutex = { };

	/// <summary>
	/// Protects the queue of messages logged at raised IRQL.
	/// </summary>
	inline KSPIN_LOCK PendingLogLock = { };

	/// <summary>
	/// Messages logged at raised IRQL, waiting for the worker thread.
	/// </summary>
	inline LIST_ENTRY PendingLogList = { };

	/// <summary>
	/// Signals the worker thread that a queued message is available.
	/// </summary>
	inline KEVENT PendingLogEvent = { };

	/// <summary>
	/// Whether the worker thread that drains the pending queue is running.
	/// </summary>
	inline BOOLEAN PendingLogWorkerRunning = FALSE;
}

/// <summary>
/// Initializes the LoggerNT library.
/// </summary>
/// <param name="InConfig">The configuration.</param>
NTSTATUS LogInitLibrary(CONST LoggerConfig& InConfig);

/// <summary>
/// Adds a logging provider to this logger instance.
/// </summary>
/// <param name="InProvider">An existing instance of the logging provider.</param>
template <class TProvider>
TProvider* LogAddProvider(OPTIONAL TProvider* InProvider = nullptr)
{
	static_assert(__is_base_of(::ILogProvider, TProvider), "The logging provider is not based on ILogProvider");
	
	// 
	// If a provider instance wasn't specified, create one.
	// 

	if (InProvider == nullptr)
	{
		InProvider = (TProvider*) ExAllocatePoolZero(NonPagedPoolNx, sizeof(TProvider), LOGGER_NT_POOL_TAG);
		InProvider = new(InProvider) TProvider();
	}
	
	// 
	// Add the provider to the list of providers.
	// 

	KIRQL OldIrql;
	KeAcquireSpinLock(&LoggerNT::ProvidersLock, &OldIrql);
	InterlockedExchangePointer((PVOID*) &LoggerNT::Providers[InterlockedIncrement(&LoggerNT::NumberOfProviders) - 1], InProvider);
	KeReleaseSpinLock(&LoggerNT::ProvidersLock, OldIrql);
	return InProvider;
}

/// <summary>
/// Logs a message of the specified log level.
/// </summary>
/// <param name="InLogLevel">The severity.</param>
/// <param name="InFormat">The format of the message.</param>
/// <param name="InArguments">The arguments for the message format.</param>
void Logv(ELogLevel InLogLevel, CONST WCHAR* InFormat, va_list InArguments);

/// <summary>
/// Logs a message of the specified log level.
/// </summary>
/// <param name="InLogLevel">The severity.</param>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void Log(ELogLevel InLogLevel, CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Trace' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogTrace(CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Debug' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogDebug(CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Information' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogInfo(CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Warning' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogWarning(CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Error' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogError(CONST WCHAR* InFormat, ...);

/// <summary>
/// Logs a message with the 'Fatal' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogFatal(CONST WCHAR* InFormat, ...);
