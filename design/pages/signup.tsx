import { slot, type Mode } from "../slots.ts";
import type { SignupFixture } from "../fixtures.ts";
import { Button } from "../components/Button.tsx";
import { PromptField } from "../components/PromptField.tsx";
import { Layout } from "./layout.tsx";

// The sign-up page. Like the sign-in form it writes no value attribute, so a refused submission is shown a
// message and never the password that was typed.
export function Signup({ mode, data }: { mode: Mode; data: SignupFixture }) {
  return (
    <Layout
      mode={mode}
      site_name={data.site_name}
      heading={data.title}
      body={
        <>
          <h1 className="text-2xl font-semibold tracking-tight">{slot(mode, "title", data.title)}</h1>
          <p className="mt-1 opacity-70">{slot(mode, "lede", data.lede)}</p>
          <p className="mt-4 text-sm text-error">{slot(mode, "message", data.message)}</p>

          <form
            className="mt-6 grid max-w-sm gap-4"
            method="post"
            action={slot(mode, "action", "/signup")}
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
              name="handle"
              label={slot(mode, "handle_label", data.handle_label)}
              autoComplete="username"
              isRequired
            />
            <PromptField
              mode={mode}
              name="password"
              label={slot(mode, "password_label", data.password_label)}
              type="password"
              autoComplete="new-password"
              isRequired
            />
            <Button className="mt-2" size="sm">{slot(mode, "submit_label", data.submit_label)}</Button>
          </form>

          <p className="mt-6 text-sm">
            <a className="link link-hover" href={slot(mode, "signin_href", "/signin")}>
              {slot(mode, "signin_label", data.signin_label)}
            </a>
          </p>
        </>
      }
    />
  );
}
