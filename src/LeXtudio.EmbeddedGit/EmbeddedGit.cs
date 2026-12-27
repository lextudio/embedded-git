using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace LeXtudio.EmbeddedGit;

/// <summary>Runs commands of git in this process. No git needs to be installed.</summary>
public static unsafe partial class EmbeddedGit
{
	const string Library = "embedded-git";
	/// <summary>The native code keeps the state of one command.</summary>
	static readonly Lock isRunning = new();

	static EmbeddedGit() => NativeLibrary.SetDllImportResolver(typeof(EmbeddedGit).Assembly, static (name, assembly, path) =>
		name == Library && OperatingSystem.IsIOS() ? NativeLibrary.GetMainProgramHandle() : NativeLibrary.Load(name, assembly, path));

	[StructLayout(LayoutKind.Sequential)]
	struct NativeHost
	{
		public nint State;
		public delegate* unmanaged[Cdecl]<nint, int, byte*, nuint, void> Write;
		public delegate* unmanaged[Cdecl]<nint, byte*, byte*, double, double, double, void> Progress;
		public delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte*, nuint, int> Open;
		public delegate* unmanaged[Cdecl]<nint, byte*, nuint, int> Read;
		public delegate* unmanaged[Cdecl]<nint, byte*, nuint, void> Reason;
		public delegate* unmanaged[Cdecl]<nint, int> IsCancelled;
		public delegate* unmanaged[Cdecl]<nint, byte*, nuint, int> Input;
	}

	[LibraryImport(Library, EntryPoint = "embedded_git_run", StringMarshalling = StringMarshalling.Utf8)]
	[UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
	private static partial int RunNative(string folder, string? home, int isTerminal, int count, string[] arguments, in NativeHost host);

	/// <summary>Runs one command on this thread, after those of other threads, and gives its exit code.</summary>
	/// <param name="folder">Where to run. The process's own current directory does not matter.</param>
	/// <param name="arguments">What follows "git".</param>
	/// <param name="host">Gets the output and makes the requests.</param>
	/// <param name="cancellationToken">Ends a transfer. Then there is an exception.</param>
	public static int Run(string folder, IEnumerable<string> arguments, GitHost host, CancellationToken cancellationToken = default)
	{
		string[] values = [.. arguments];
		lock (isRunning) {
			cancellationToken.ThrowIfCancellationRequested();
			var run = new Run(host, cancellationToken);
			GCHandle handle = GCHandle.Alloc(run);
			try {
				var native = new NativeHost {
					State = GCHandle.ToIntPtr(handle),
					Write = &Write,
					Progress = &Progress,
					Open = &Open,
					Read = &Read,
					Reason = &Reason,
					IsCancelled = &IsCancelled,
					Input = &Input,
				};
				int code = RunNative(Path.GetFullPath(folder), host.HomeFolder, host.IsTerminal ? 1 : 0, values.Length, values, native);
				run.Flush();
				run.Failure?.Throw();
				cancellationToken.ThrowIfCancellationRequested();
				return code;
			} finally {
				run.Dispose();
				handle.Free();
			}
		}
	}

	static Run Of(nint state) => (Run)GCHandle.FromIntPtr(state).Target!;

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static void Write(nint state, int isError, byte* text, nuint length) => Of(state).Write(isError != 0, new(text, (int)length));

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static void Progress(nint state, byte* name, byte* phase, double done, double total, double bytes)
		=> Of(state).Progress(Marshal.PtrToStringUTF8((nint)name)!, Marshal.PtrToStringUTF8((nint)phase)!, (long)done, (long)total, (long)bytes);

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static int Open(nint state, byte* method, byte* address, byte* body, nuint length)
		=> Of(state).Open(Marshal.PtrToStringUTF8((nint)method)!, Marshal.PtrToStringUTF8((nint)address)!, new ReadOnlySpan<byte>(body, (int)length).ToArray());

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static int Read(nint state, byte* into, nuint length) => Of(state).Read(new(into, (int)length));

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static void Reason(nint state, byte* into, nuint length)
	{
		byte[] text = Encoding.UTF8.GetBytes(Of(state).Reason);
		int count = Math.Min(text.Length, (int)length - 1);
		text.AsSpan(0, count).CopyTo(new(into, count));
		into[count] = 0;
	}

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static int Input(nint state, byte* into, nuint length) => Of(state).ReadInput(new(into, (int)length));

	[UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
	static int IsCancelled(nint state) => Of(state).IsCancelled ? 1 : 0;
}
