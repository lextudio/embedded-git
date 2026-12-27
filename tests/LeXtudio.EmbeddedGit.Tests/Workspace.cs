using System.Diagnostics;
using System.Text;

[assembly: CollectionBehavior(DisableTestParallelization = true)]

namespace LeXtudio.EmbeddedGit.Tests;

/// <summary>A folder of one test, with a home of its own. Both kinds of git run in it as the same user.</summary>
sealed class Workspace : IDisposable
{
	public Workspace()
	{
		Root = Directory.CreateTempSubdirectory("embedded-git-").FullName;
		if (OperatingSystem.IsMacOS() && Root.StartsWith("/var/"))
			Root = "/private" + Root;
		Home = Create("home");
		File.WriteAllText(Path.Combine(Home, ".gitconfig"),
			"[user]\n\tname = Ada\n\temail = ada@example.com\n[init]\n\tdefaultBranch = main\n[core]\n\tautocrlf = false\n[commit]\n\tgpgsign = false\n[advice]\n\tstatusHints = true\n");
	}

	public string Root { get; }
	public string Home { get; }

	public string Create(string name) => Directory.CreateDirectory(Path.Combine(Root, name)).FullName;

	public void Write(string file, string text)
	{
		string path = Path.Combine(Root, file);
		Directory.CreateDirectory(Path.GetDirectoryName(path)!);
		File.WriteAllText(path, text);
	}

	public string Read(string file) => File.ReadAllText(Path.Combine(Root, file));

	/// <summary>The git of the machine.</summary>
	public (int Code, string Text) RunInstalled(string folder, params string[] arguments)
	{
		var start = new ProcessStartInfo("git") {
			WorkingDirectory = Path.Combine(Root, folder), RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Encoding.UTF8,
		};
		foreach (string argument in arguments)
			start.ArgumentList.Add(argument);
		start.Environment["GIT_CONFIG_GLOBAL"] = Path.Combine(Home, ".gitconfig");
		start.Environment["GIT_CONFIG_NOSYSTEM"] = "1";
		start.Environment["GIT_TERMINAL_PROMPT"] = "0";
		start.Environment["LC_ALL"] = "C";
		using Process process = Process.Start(start)!;
		Task<string> errors = process.StandardError.ReadToEndAsync();
		string output = process.StandardOutput.ReadToEnd();
		process.WaitForExit();
		return (process.ExitCode, output + errors.Result);
	}

	public (int Code, string Text) Run(string folder, string[] arguments, GitHost? like = null, CancellationToken cancellationToken = default)
	{
		var text = new StringBuilder();
		var errors = new StringBuilder();
		var host = new GitHost {
			HomeFolder = Home, IsTerminal = like?.IsTerminal ?? false, Progress = like?.Progress, GetCredential = like?.GetCredential,
			Write = (part, isError) => (isError ? errors : text).Append(part),
		};
		int code = EmbeddedGit.Run(Path.Combine(Root, folder), arguments, host, cancellationToken);
		return (code, $"{text}{errors}");
	}

	/// <summary>Fails with the output of the command if that did not work.</summary>
	public string Do(string folder, params string[] arguments)
	{
		var (code, text) = Run(folder, arguments);
		Assert.True(code == 0, $"git {string.Join(' ', arguments)}: {code}\n{text}");
		return text;
	}

	public string DoInstalled(string folder, params string[] arguments)
	{
		var (code, text) = RunInstalled(folder, arguments);
		Assert.True(code == 0, $"installed git {string.Join(' ', arguments)}: {code}\n{text}");
		return text;
	}

	public void Dispose()
	{
		foreach (string file in Directory.EnumerateFiles(Root, "*", SearchOption.AllDirectories))
			File.SetAttributes(file, FileAttributes.Normal); // Git's objects are read-only.
		Directory.Delete(Root, recursive: true);
	}
}
