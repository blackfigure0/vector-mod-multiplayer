using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Authorization;
using Microsoft.AspNetCore.Mvc;
using Microsoft.AspNetCore.Mvc.RazorPages;
using Microsoft.AspNetCore.RateLimiting;

namespace VectorAdmin.Pages;

[AllowAnonymous]
[EnableRateLimiting("password")]
public sealed class AccessModel : PageModel
{
    public bool Rejected { get; private set; }

    public IActionResult OnGet() => User.Identity?.IsAuthenticated == true ? RedirectToPage("/Index") : Page();

    public async Task<IActionResult> OnPostAsync(string? password)
    {
        var principal = HttpContext.RequestServices.GetRequiredService<AdminAccess>().Unlock(password);
        if (principal is null)
        {
            Rejected = true;
            Response.StatusCode = StatusCodes.Status401Unauthorized;
            return Page();
        }
        await HttpContext.SignInAsync(principal);
        return RedirectToPage("/Index");
    }
}