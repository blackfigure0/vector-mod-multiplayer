const refreshLink = document.getElementById("refresh-status");
const indicator = document.getElementById("live-update-status");
let updating = false;
let unlocked = true;
const pending = new Map();

function hasOpenEdit(section) {
    if (section.contains(document.activeElement) || section.querySelector("details[open]")) return true;
    return Array.from(section.querySelectorAll("input:not([type=hidden]), textarea, select"))
        .some(field => !field.closest("details:not([open])") && (field instanceof HTMLSelectElement
            ? field.selectedIndex > 0 && !field.selectedOptions[0].defaultSelected
            : field.value !== field.defaultValue));
}

function refreshSections() {
    let paused = false;
    for (const [id, update] of pending) {
        const current = document.getElementById(id);
        if (current.dataset.live === update.dataset.live) {
            pending.delete(id);
            continue;
        }
        if (hasOpenEdit(current)) {
            paused = true;
            continue;
        }
        current.replaceWith(update);
        pending.delete(id);
    }
    return paused;
}

function liveUrl() {
    const url = new URL(refreshLink.href);
    url.searchParams.delete("probe");
    url.searchParams.set("handler", "Live");
    for (const section of document.querySelectorAll("[data-live]")) {
        url.searchParams.set(section.id, (pending.get(section.id) ?? section).dataset.live);
    }
    return url;
}

async function updateDashboard() {
    if (updating || !unlocked || document.visibilityState !== "visible") return;
    updating = true;
    try {
        const response = await fetch(liveUrl(), {
            cache: "no-store", redirect: "manual", signal: AbortSignal.timeout(5000)
        });
        if (response.type === "opaqueredirect" || response.status === 401) {
            unlocked = false;
            indicator.textContent = "Panel locked. Use Refresh status to unlock.";
            return;
        }
        if (!response.ok) throw new Error("Could not refresh the dashboard.");
        if (response.status !== 204) {
            const page = new DOMParser().parseFromString(await response.text(), "text/html");
            const updates = page.getElementById("dashboard-update");
            if (!updates || [...updates.children].some(update => !update.dataset.live ||
                !document.getElementById(update.id)?.dataset.live)) throw new Error("Invalid dashboard update.");
            for (const update of updates.children) pending.set(update.id, update);
        }
        const paused = refreshSections();
        const message = paused ? "Live updates paused for edited sections." : "Live updates on";
        if (indicator.textContent !== message) indicator.textContent = message;
    } catch {
        const message = "Live update failed. Showing the last update.";
        if (indicator.textContent !== message) indicator.textContent = message;
    } finally {
        updating = false;
    }
}

window.setInterval(updateDashboard, 2500);
document.addEventListener("visibilitychange", updateDashboard);
updateDashboard();