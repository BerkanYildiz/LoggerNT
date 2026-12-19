#include "../Headers/LoggerNT.h"
using namespace LoggerNT;

/// <summary>
/// A message logged at raised IRQL, queued for the worker thread.
/// </summary>
struct LOG_PENDING_MESSAGE
{
	LIST_ENTRY ListEntry;
	ELogLevel Level;
	SIZE_T MessageSize;
	WCHAR Message[ANYSIZE_ARRAY];
};

/// <summary>
/// Delivers a formatted message to every provider. Must be called at PASSIVE_LEVEL.
/// </summary>
/// <param name="InLogLevel">The severity.</param>
/// <param name="InMessage">The message.</param>
static VOID DeliverMessage(ELogLevel InLogLevel, CONST WCHAR* InMessage)
{
	// 
	// Providers such as the file provider perform blocking I/O, so they are
	// serialized with a mutex at PASSIVE_LEVEL instead of a spin lock.
	// 

	KeWaitForSingleObject(&ProviderMutex, Executive, KernelMode, FALSE, nullptr);

	ILogProvider* LocalProviders[16] = { };
	LONG ProviderCount = 0;

	KIRQL OldIrql;
	KeAcquireSpinLock(&ProvidersLock, &OldIrql);

	ProviderCount = min(NumberOfProviders, 16);

	for (LONG ProviderIdx = 0; ProviderIdx < ProviderCount; ++ProviderIdx)
		LocalProviders[ProviderIdx] = Providers[ProviderIdx];

	KeReleaseSpinLock(&ProvidersLock, OldIrql);

	for (LONG ProviderIdx = 0; ProviderIdx < ProviderCount; ++ProviderIdx)
	{
		if (LocalProviders[ProviderIdx] != nullptr)
			LocalProviders[ProviderIdx]->Log(InLogLevel, InMessage);
	}

	KeReleaseMutex(&ProviderMutex, FALSE);
}

/// <summary>
/// Drains every queued message at PASSIVE_LEVEL.
/// </summary>
static VOID FlushPendingMessages()
{
	for (;;)
	{
		KIRQL OldIrql;
		KeAcquireSpinLock(&PendingLogLock, &OldIrql);

		PLIST_ENTRY Entry = nullptr;

		if (!IsListEmpty(&PendingLogList))
			Entry = RemoveHeadList(&PendingLogList);

		KeReleaseSpinLock(&PendingLogLock, OldIrql);

		if (Entry == nullptr)
			break;

		auto* Message = CONTAINING_RECORD(Entry, LOG_PENDING_MESSAGE, ListEntry);
		DeliverMessage(Message->Level, &Message->Message[0]);
		ExFreePoolWithTag(Message, LOGGER_NT_POOL_TAG);
	}
}

/// <summary>
/// The worker thread that delivers messages logged at raised IRQL.
/// </summary>
/// <param name="InContext">Unused.</param>
static VOID LogWorkerThread(PVOID InContext)
{
	UNREFERENCED_PARAMETER(InContext);

	for (;;)
	{
		KeWaitForSingleObject(&PendingLogEvent, Executive, KernelMode, FALSE, nullptr);
		KeClearEvent(&PendingLogEvent);
		FlushPendingMessages();
	}
}

/// <summary>
/// Initializes the LoggerNT library.
/// </summary>
/// <param name="InConfig">The configuration.</param>
NTSTATUS LogInitLibrary(CONST LoggerConfig& InConfig)
{
	if (IsSetup == FALSE)
	{
		KeInitializeSpinLock(&ProvidersLock);
		KeInitializeSpinLock(&PendingLogLock);
		InitializeListHead(&PendingLogList);
		KeInitializeEvent(&PendingLogEvent, NotificationEvent, FALSE);
		KeInitializeMutex(&ProviderMutex, 0);

		HANDLE WorkerThreadHandle = nullptr;

		if (NT_SUCCESS(PsCreateSystemThread(&WorkerThreadHandle, THREAD_ALL_ACCESS, nullptr, nullptr, nullptr, &LogWorkerThread, nullptr)))
		{
			ZwClose(WorkerThreadHandle);
			PendingLogWorkerRunning = TRUE;
		}

		IsSetup = TRUE;
	}

	Config = InConfig;
	return STATUS_SUCCESS;
}

/// <summary>
/// Logs a message of the specified log level.
/// </summary>
/// <param name="InLogLevel">The severity.</param>
/// <param name="InFormat">The format of the message.</param>
/// <param name="InArguments">The arguments for the message format.</param>
void Logv(ELogLevel InLogLevel, CONST WCHAR* InFormat, va_list InArguments)
{
	// 
	// Check whether this log should be processed or not.
	// 

	if (IsSetup == FALSE || InLogLevel < Config.MinimumLevel)
		return;

	// 
	// Calculate the number of characters required for the formatting.
	// 

	va_list LengthArguments = InArguments;

	auto const NumberOfCharactersRequired = _vsnwprintf(nullptr, 0, InFormat, LengthArguments);

	if (NumberOfCharactersRequired <= 0)
		return;

	SIZE_T const MessageCharacters = (SIZE_T) NumberOfCharactersRequired + 1;
	SIZE_T const MessageSize = (MessageCharacters + 1) * sizeof(WCHAR);

	// 
	// At PASSIVE_LEVEL the message can be delivered synchronously. Above
	// PASSIVE_LEVEL (IO completion routines and DPCs) the providers must not
	// run, so the message is queued for the worker thread instead.
	// 

	if (KeGetCurrentIrql() == PASSIVE_LEVEL)
	{
		WCHAR StackBuffer[1024] = { };
		WCHAR* MessageBuffer = &StackBuffer[0];
		BOOLEAN IsHeapAllocated = FALSE;

		if (MessageSize > sizeof(StackBuffer))
		{
			MessageBuffer = (WCHAR*) ExAllocatePoolZero(NonPagedPoolNx, MessageSize, LOGGER_NT_POOL_TAG);

			if (MessageBuffer == nullptr)
				return;

			IsHeapAllocated = TRUE;
		}

		va_list FormatArguments = InArguments;

		if (vswprintf_s(MessageBuffer, MessageCharacters + 1, InFormat, FormatArguments) <= 0)
		{
			if (IsHeapAllocated)
				ExFreePoolWithTag(MessageBuffer, LOGGER_NT_POOL_TAG);

			return;
		}

		MessageBuffer[MessageCharacters - 1] = L'\n';
		MessageBuffer[MessageCharacters] = L'\0';

		DeliverMessage(InLogLevel, MessageBuffer);

		if (IsHeapAllocated)
			ExFreePoolWithTag(MessageBuffer, LOGGER_NT_POOL_TAG);

		return;
	}

	if (PendingLogWorkerRunning == FALSE)
		return;

	auto* Message = (LOG_PENDING_MESSAGE*) ExAllocatePoolZero(NonPagedPoolNx, FIELD_OFFSET(LOG_PENDING_MESSAGE, Message) + MessageSize, LOGGER_NT_POOL_TAG);

	if (Message == nullptr)
		return;

	va_list FormatArguments = InArguments;

	if (vswprintf_s(&Message->Message[0], MessageCharacters + 1, InFormat, FormatArguments) <= 0)
	{
		ExFreePoolWithTag(Message, LOGGER_NT_POOL_TAG);
		return;
	}

	Message->Message[MessageCharacters - 1] = L'\n';
	Message->Message[MessageCharacters] = L'\0';
	Message->Level = InLogLevel;
	Message->MessageSize = MessageSize;

	if (KeGetCurrentIrql() < DISPATCH_LEVEL)
	{
		KIRQL OldIrql;
		KeAcquireSpinLock(&PendingLogLock, &OldIrql);
		InsertTailList(&PendingLogList, &Message->ListEntry);
		KeReleaseSpinLock(&PendingLogLock, OldIrql);
	}
	else
	{
		KeAcquireSpinLockAtDpcLevel(&PendingLogLock);
		InsertTailList(&PendingLogList, &Message->ListEntry);
		KeReleaseSpinLockFromDpcLevel(&PendingLogLock);
	}

	KeSetEvent(&PendingLogEvent, IO_NO_INCREMENT, FALSE);
}

/// <summary>
/// Logs a message of the specified log level.
/// </summary>
/// <param name="InLogLevel">The severity.</param>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void Log(ELogLevel InLogLevel, CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(InLogLevel, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Trace' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogTrace(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Trace, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Debug' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogDebug(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Debug, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Information' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogInfo(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Information, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Warning' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogWarning(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Warning, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Error' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogError(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Error, InFormat, Arguments);
}

/// <summary>
/// Logs a message with the 'Fatal' severity level.
/// </summary>
/// <param name="InFormat">The format of the message.</param>
/// <param name="...">The arguments for the message format.</param>
void LogFatal(CONST WCHAR* InFormat, ...)
{
	va_list Arguments;
	va_start(Arguments, InFormat);
	Logv(ELogLevel::Fatal, InFormat, Arguments);
}
