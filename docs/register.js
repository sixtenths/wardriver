const form = document.querySelector("#scout-registration");
const nameInput = document.querySelector("#contributor-name");
const submit = form.querySelector('button[type="submit"]');
const message = document.querySelector("#registration-message");
const result = document.querySelector("#registration-result");
const contributor = document.querySelector("#registered-name");
const key = document.querySelector("#registered-key");
const copy = document.querySelector("#copy-upload-key");
const use = document.querySelector("#use-upload-key");

function report(text, state = "") {
  message.textContent = text;
  message.dataset.state = state;
}

form.addEventListener("submit", async (event) => {
  event.preventDefault();
  if (submit.disabled) return;
  submit.disabled = true;
  report("Reserving your name…");
  try {
    const response = await fetch(form.dataset.endpoint, {
      method: "POST",
      credentials: "omit",
      cache: "no-store",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ name: nameInput.value }),
    });

    const data = await response.json();
    if (!response.ok) {
      const error = typeof data.error === "string" && data.error;
      report(error || "The name could not be registered. Try again.", "error");
      nameInput.focus();
      return;
    }

    if (typeof data.name !== "string" || !/^[A-Za-z0-9_-]{43}$/.test(data.token)) {
      report("The signup service returned an unexpected response.", "error");
      return;
    }

    contributor.textContent = data.name;
    key.value = data.token;
    form.hidden = true;
    result.hidden = false;
    report("Name reserved. Save your private upload key.");
    key.focus();
    key.select();
  } catch {
    report("Couldn’t reach the signup service. Check your connection and try again.", "error");
  } finally {
    submit.disabled = false;
  }
});

copy.addEventListener("click", async () => {
  if (!key.value) return;
  try {
    await navigator.clipboard.writeText(key.value);
    report("Upload key copied.");
  } catch {
    key.focus();
    key.select();
    report("Select and copy the highlighted upload key.");
  }
});

if (use) {
  use.addEventListener("click", () => {
    const option = document.querySelector('input[name="firmware"][value="named"]');
    const field = document.querySelector("#contributor-key");
    if (option.disabled || option.closest("fieldset").disabled) {
      report("Save the key and use Chrome or Edge on a computer to flash your Scout.");
      return;
    }
    option.checked = true;
    field.value = key.value;
    option.dispatchEvent(new Event("change", { bubbles: true }));
    document.querySelector("#install-firmware").scrollIntoView({ block: "start" });
    option.focus({ preventScroll: true });
  });
}
