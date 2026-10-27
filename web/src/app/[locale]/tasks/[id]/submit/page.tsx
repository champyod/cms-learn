// The code-entry screen. A server page reads the task through the same page model as the task view and
// hands the client component only what it needs: the copy object and whether the task may be submitted
// to. Nothing about the bank reaches the browser bundle.
import { notFound } from "next/navigation";
import type { Metadata } from "next";
import { LOCALES, readBank, StatementMissing, TaskNotFound, taskView } from "@/lib/bank";
import { copy } from "@/lib/i18n";
import { BrandBar, LocaleSwitch, Panel } from "@/components/ui";
import { StatusChip } from "@/components/task-facts";
import { CodeEntry } from "@/components/code-entry";

interface RouteParams {
  locale: string;
  id: string;
}

export const generateStaticParams = async (): Promise<RouteParams[]> => {
  const bank = readBank();
  return bank.tasks.flatMap((task) => task.locales.map((locale) => ({ locale, id: task.id })));
};

const load = (params: RouteParams) => {
  if (!LOCALES.some((locale) => locale === params.locale)) notFound();
  const locale = params.locale as (typeof LOCALES)[number];
  try {
    return taskView(readBank(), params.id, locale);
  } catch (error) {
    if (error instanceof TaskNotFound || error instanceof StatementMissing) notFound();
    throw error;
  }
};

export const generateMetadata = async ({ params }: { params: Promise<RouteParams> }): Promise<Metadata> => {
  const view = load(await params);
  return { title: `${copy(view.locale).submitTitle} · ${view.title}` };
};

const SubmitPage = async ({ params }: { params: Promise<RouteParams> }) => {
  const view = load(await params);
  const dictionary = copy(view.locale);

  return (
    <>
      <BrandBar>
        <span className="crumb">
          / <a href={`/${view.locale}/tasks/${view.id}`}>{view.title}</a>
        </span>
        <LocaleSwitch
          current={view.locale}
          path={`/tasks/${view.id}/submit`}
          locales={view.locales}
          label={dictionary.localeSwitchLabel}
        />
      </BrandBar>

      <Panel>
        <div className="row">
          <h1 style={{ margin: 0 }}>{dictionary.submitTitle}</h1>
          <StatusChip view={view} copy={dictionary} />
          <div className="grow" />
          <a className="btn ghost" href={`/${view.locale}/tasks/${view.id}`}>
            {dictionary.backToTask}
          </a>
        </div>
        <p className="small muted" style={{ marginTop: "var(--s-2)" }}>
          {dictionary.submitIntro}
        </p>
      </Panel>

      <Panel>
        <CodeEntry copy={dictionary} servable={view.servable} />
      </Panel>
    </>
  );
};

export default SubmitPage;
