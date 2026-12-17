using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Threading.RateLimiting;
using Microsoft.AspNetCore.Authentication.Cookies;
using Microsoft.AspNetCore.Authorization;
using Microsoft.AspNetCore.DataProtection;
using Microsoft.AspNetCore.RateLimiting;
using VectorAdmin;

if (args is not [var configPath])
{
    Console.Error.WriteLine("Usage: VectorAdmin CONFIG.json");
    return 2;
}

var settings = AdminSettings.Load(configPath);
var access = new AdminAccess(settings.PasswordFile);
using var store = new AdminStore(settings);
var builder = WebApplication.CreateBuilder(new WebApplicationOptions
{
    ContentRootPath = AppContext.BaseDirectory,
    Args = []
});
builder.WebHost.ConfigureKestrel(options =>
{
    options.Listen(IPAddress.Loopback, store.Settings.Port);
    options.AddServerHeader = false;
    options.Limits.MaxRequestBodySize = 4096;
    options.Limits.MaxRequestHeadersTotalSize = 8192;
    options.Limits.MaxConcurrentConnections = 32;
    options.Limits.RequestHeadersTimeout = TimeSpan.FromSeconds(5);
});

var cookieSuffix = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(Path.GetFullPath(configPath))))[..12];
builder.Services.AddSingleton(store);
builder.Services.AddSingleton(access);
builder.Services.AddSingleton(services => new MasterHealth(services.GetRequiredService<IHttpClientFactory>(), settings.MasterHealth));
builder.Services.AddHttpClient("master", client => client.Timeout = TimeSpan.FromSeconds(2))
    .ConfigurePrimaryHttpMessageHandler(() => new HttpClientHandler { AllowAutoRedirect = false, UseProxy = false });
builder.Services.AddDataProtection().UseEphemeralDataProtectionProvider();
builder.Services.AddAuthentication(CookieAuthenticationDefaults.AuthenticationScheme)
    .AddCookie(options =>
    {
        options.LoginPath = "/access";
        options.Cookie.Name = "VectorAdmin." + cookieSuffix;
        options.Cookie.HttpOnly = true;
        options.Cookie.SameSite = SameSiteMode.Strict;
        options.Cookie.SecurePolicy = CookieSecurePolicy.SameAsRequest;
        options.ExpireTimeSpan = TimeSpan.FromHours(2);
        options.SlidingExpiration = false;
        options.Events.OnValidatePrincipal = context =>
        {
            if (!access.IsActive(context.Principal)) context.RejectPrincipal();
            return Task.CompletedTask;
        };
    });
builder.Services.AddAuthorization(options =>
    options.FallbackPolicy = new AuthorizationPolicyBuilder().RequireAuthenticatedUser().Build());
builder.Services.AddAntiforgery(options => options.Cookie.Name = "VectorAdmin.Csrf." + cookieSuffix);
builder.Services.AddRateLimiter(options =>
{
    options.RejectionStatusCode = StatusCodes.Status429TooManyRequests;
    options.AddPolicy("password", context => HttpMethods.IsPost(context.Request.Method)
        ? RateLimitPartition.GetFixedWindowLimiter("unlock", _ => new()
        {
            PermitLimit = 8,
            Window = TimeSpan.FromMinutes(1),
            AutoReplenishment = true
        })
        : RateLimitPartition.GetNoLimiter("read"));
    options.OnRejected = async (context, cancellationToken) =>
    {
        await context.HttpContext.Response.WriteAsync("Too many password attempts. Wait a minute and try again.", cancellationToken);
    };
});
builder.Services.AddRazorPages();

var app = builder.Build();
try { store.RecoverPending(); }
catch (Exception error) when (AdminStore.IsStateError(error))
{
    app.Logger.LogWarning("Pending administrative action could not be reconciled ({ErrorType}). Check pending audit and state files.",
        error.GetType().Name);
}
app.Use(async (context, next) =>
{
    if (context.Request.Host.Host is not ("127.0.0.1" or "localhost"))
    {
        context.Response.StatusCode = StatusCodes.Status400BadRequest;
        return;
    }
    context.Response.Headers.CacheControl = "no-store";
    context.Response.Headers.XContentTypeOptions = "nosniff";
    context.Response.Headers.ContentSecurityPolicy =
        "default-src 'none'; script-src 'self'; connect-src 'self'; style-src 'self'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'";
    context.Response.Headers["Referrer-Policy"] = "no-referrer";
    await next(context);
});
app.UseExceptionHandler("/error");
app.UseStaticFiles();
app.UseRouting();
app.UseRateLimiter();
app.UseAuthentication();
app.UseAuthorization();
app.MapRazorPages();
app.Map("/error", () => Results.Problem("The administration request could not be completed. Check the service log.",
    statusCode: StatusCodes.Status500InternalServerError)).AllowAnonymous();
await app.RunAsync();
return 0;