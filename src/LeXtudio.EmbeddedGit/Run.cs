using System.Net;
using System.Net.Http.Headers;
using System.Runtime.ExceptionServices;
using System.Text;

namespace LeXtudio.EmbeddedGit;

/// <summary>One command. No exception may get into the native code: it is kept, and the command ends.</summary>
sealed class Run(GitHost host, CancellationToken cancellationToken) : IDisposable
{
	readonly Decoder output = Encoding.UTF8.GetDecoder(), errors = Encoding.UTF8.GetDecoder();
	readonly Dictionary<string, AuthenticationHeaderValue> credentials = [];
	/// <summary>Where renamed repositories are now, as the first request of a transfer is told. No other request may follow a redirection.</summary>
	readonly Dictionary<string, string> moved = [];
	HttpResponseMessage? answer;
	Stream? content;

	public ExceptionDispatchInfo? Failure { get; private set; }
	public string Reason { get; private set; } = "";
	public bool IsCancelled => Failure != null || cancellationToken.IsCancellationRequested;

	T Try<T>(Func<T> work, T failed)
	{
		try {
			return Failure == null ? work() : failed;
		} catch (Exception e) {
			Failure = ExceptionDispatchInfo.Capture(e);
			return failed;
		}
	}

	public void Write(bool isError, ReadOnlySpan<byte> bytes) => Write(isError, bytes, isLast: false);

	void Write(bool isError, ReadOnlySpan<byte> bytes, bool isLast)
	{
		Decoder decoder = isError ? errors : output;
		var characters = new char[decoder.GetCharCount(bytes, isLast)];
		int count = decoder.GetChars(bytes, characters, isLast);
		if (count > 0)
			Try(() => { host.Write?.Invoke(new(characters, 0, count), isError); return 0; }, 0);
	}

	public void Flush()
	{
		Write(false, [], isLast: true);
		Write(true, [], isLast: true);
	}

	public void Progress(string name, string phase, long done, long total, long bytes)
		=> Try(() => { host.Progress?.Invoke(new(name, phase, done, total, bytes)); return 0; }, 0);

	public int Open(string method, string address, byte[] body)
	{
		Reason = "the request was given up";
		return Try(() => {
			Close();
			int end = address.LastIndexOf(".git/", StringComparison.Ordinal);
			string repository = address[..end], request = address[end..];
			var uri = new Uri(moved.GetValueOrDefault(repository, repository) + request);
			credentials.TryGetValue(uri.Authority, out var credential);
			answer = Send(method, uri, body, credential);
			if (answer.StatusCode == HttpStatusCode.Unauthorized && credential == null && host.GetCredential?.Invoke(uri) is { } user) {
				answer.Dispose();
				credentials[uri.Authority] = credential = new("Basic", Convert.ToBase64String(Encoding.UTF8.GetBytes($"{user.UserName}:{user.Password}")));
				answer = Send(method, uri, body, credential);
			}
			if (answer.StatusCode == HttpStatusCode.OK) {
				content = answer.Content.ReadAsStream(cancellationToken);
				if (answer.RequestMessage?.RequestUri is { } last && last != uri && last.AbsoluteUri.EndsWith(request, StringComparison.Ordinal))
					moved[repository] = last.AbsoluteUri[..^request.Length];
			}
			Reason = answer.StatusCode switch {
				HttpStatusCode.Unauthorized or HttpStatusCode.Forbidden => $"{uri.Host} does not let you do this. Is the repository there, and are you signed in?",
				HttpStatusCode.NotFound => "the repository was not found",
				var status => $"{uri.Host} answered {(int)status} {answer.ReasonPhrase}",
			};
			return (int)answer.StatusCode;
		}, 0);
	}

	HttpResponseMessage Send(string method, Uri uri, byte[] body, AuthenticationHeaderValue? credential)
	{
		using var request = new HttpRequestMessage(new(method), uri);
		request.Headers.UserAgent.ParseAdd("git/2.0"); // GitHub answers other programs with a page.
		request.Headers.Authorization = credential;
		if (method == "POST") {
			string service = uri.Segments[^1];
			request.Content = new ByteArrayContent(body);
			request.Content.Headers.ContentType = new($"application/x-{service}-request");
			request.Headers.Accept.ParseAdd($"application/x-{service}-result");
		}
		// Not Client.Send: some handlers of mobile systems do not have it.
		return Task.Run(() => host.Client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, cancellationToken), cancellationToken).GetAwaiter().GetResult();
	}

	public unsafe int Read(Span<byte> into)
	{
		fixed (byte* start = into) {
			nint address = (nint)start;
			int length = into.Length;
			return Try(() => content!.Read(new Span<byte>((void*)address, length)), -1);
		}
	}

	public unsafe int ReadInput(Span<byte> into)
	{
		fixed (byte* start = into) {
			nint address = (nint)start;
			int length = into.Length;
			return Try(() => host.Input?.Read(new Span<byte>((void*)address, length)) ?? 0, -1);
		}
	}

	void Close()
	{
		content?.Dispose();
		answer?.Dispose();
		content = null;
		answer = null;
	}

	public void Dispose() => Close();
}
