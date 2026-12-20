import { slot, type Mode } from "../slots.ts";
import type { SigninFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

// The sign-in page. Neither input carries a default: the form is written again empty on every visit, so a
// password can never be echoed back into the field it came from.
export function Signin({ mode, data }: { mode: Mode; data: SigninFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="page-shell">
          <div className="auth-split">
            <div className="auth-aside">
              <h1>{slot(mode, "title", data.title)}</h1>
              <p>{slot(mode, "lede", data.lede)}</p>
              <p className="text-sm text-error">{slot(mode, "message", data.message)}</p>
            </div>
            <FluidBox label={slot(mode, "title", data.title)}>
              <form
                className="grid gap-5"
                method="post"
                action={slot(mode, "action", "/signin")}
                onSubmit={mode === "template" ? undefined : (event) => event.preventDefault()}
              >
                <PromptField
                  mode={mode}
                  name="email"
                  label={slot(mode, "email_label", data.email_label)}
                  type="email"
                  autoComplete="email"
                  isRequired
                  placeholder={slot(mode, "email_placeholder", data.email_label)}
                />
                <PromptField
                  mode={mode}
                  name="password"
                  label={slot(mode, "password_label", data.password_label)}
                  type="password"
                  autoComplete="current-password"
                  isRequired
                />
                <div className="flex flex-wrap items-center justify-between gap-4 pt-2">
                  <Button size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
                  <a className="link link-hover text-sm" href={slot(mode, "signup_href", "/signup")}>
                    {slot(mode, "signup_label", data.signup_label)}
                  </a>
                </div>
              </form>
            </FluidBox>
          </div>
        </div>
      }
    />
  );
}
