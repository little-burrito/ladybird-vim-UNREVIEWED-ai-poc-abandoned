const enableVimKeybindings = document.querySelector("#enable-vim-keybindings");
const disabledSitesSection = document.querySelector("#vim-keybindings-disabled-sites-section");
const disabledSites = document.querySelector("#vim-keybindings-disabled-sites");

function createDisabledSiteRow(site) {
    const row = document.createElement("div");

    const tile = document.createElement("span");
    tile.className = "letter-tile";
    tile.setAttribute("aria-hidden", "true");
    tile.textContent = site.charAt(0).toUpperCase();

    const name = document.createElement("span");
    name.className = "item-name";
    name.textContent = site;

    const turnBackOn = document.createElement("button");
    turnBackOn.className = "link-button";
    turnBackOn.textContent = "Turn back on";
    turnBackOn.setAttribute("aria-label", `Turn vim keybindings back on for ${site}`);
    turnBackOn.addEventListener("click", () => {
        ladybird.sendMessage("setVimKeybindingsEnabledForSite", { site, enabled: true });
    });

    row.append(tile, name, turnBackOn);
    return row;
}

function loadSettings(settings) {
    if (!Object.hasOwn(settings, "vimKeybindings")) {
        return;
    }

    const vimKeybindings = settings.vimKeybindings;
    enableVimKeybindings.checked = vimKeybindings.enabled;

    const sites = [...(vimKeybindings.disabledSites ?? [])].sort();
    disabledSites.replaceChildren(...sites.map(createDisabledSiteRow));
    disabledSitesSection.hidden = sites.length === 0;
}

enableVimKeybindings.addEventListener("change", () => {
    ladybird.sendMessage("setVimKeybindingsEnabled", enableVimKeybindings.checked);
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
