import { slot, type Mode } from "../slots.ts";
import type { SigninFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { FluidBox } from "../components/FluidBox.tsx";
import { Layout } from "./layout.tsx";

export function Signin({ mode, data }: { mode: Mode; data: SigninFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <div className="auth-solo">
          <div className="auth-solo-head">
            <h1>{slot(mode, "title", data.title)}</h1>
            <p>{slot(mode, "lede", data.lede)}</p>
            <p className="text-sm text-error">{slot(mode, "message", data.message)}</p>
          </div>

          <FluidBox label={slot(mode, "title", data.title)}>
            <form
              className="grid gap-4"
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
              <Button className="mt-2 w-full" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
            </form>
          </FluidBox>

          <p className="auth-alt text-sm">
            <a className="link link-hover" href={slot(mode, "signup_href", "/signup")}>
              {slot(mode, "signup_label", data.signup_label)}
            </a>
          </p>
        </div>
      }
    />
  );
}
