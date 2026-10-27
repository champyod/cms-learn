// The task view: statement, samples, and the facts a student needs before writing code.
//
// Everything rendered here comes from `taskView()` — the single page model that the gate sweep also
// builds — so the page, the test and the bank check cannot disagree about what a task shows.
import { notFound } from "next/navigation";
import type { Metadata } from "next";
import { LOCALES, readBank, StatementMissing, TaskNotFound, taskView } from "@/lib/bank";
import { copy } from "@/lib/i18n";
import { BrandBar, Chip, LocaleSwitch, Panel } from "@/components/ui";
import { FactsList, StatusChip } from "@/components/task-facts";
import { StatementPanel } from "@/components/statement";

interface RouteParams {
  locale: string;
  id: string;
}

export const generateStaticParams = async (): Promise<RouteParams[]> => {
  const bank = readBank();
  return bank.tasks.flatMap((task) =>
    task.locales.map((locale) => ({ locale, id: task.id })),
  );
};

const load = (params: RouteParams) => {
  if (!LOCALES.some((locale) => locale === params.locale)) notFound();
  const locale = params.locale as (typeof LOCALES)[number];
  try {
    return taskView(readBank(), params.id, locale);
  } catch (error) {
    // A task or a locale that is not in the bank is a 404. A statement outside the supported markdown
    // subset is a broken bank, so it propagates and the page fails loudly instead of hiding it.
    if (error instanceof TaskNotFound || error instanceof StatementMissing) notFound();
    throw error;
  }
};

export const generateMetadata = async ({ params }: { params: Promise<RouteParams> }): Promise<Metadata> => {
  const view = load(await params);
  return { title: `${view.title} · cms-learn` };
};

const TaskPage = async ({ params }: { params: Promise<RouteParams> }) => {
  const route = await params;
  const view = load(route);
  const dictionary = copy(view.locale);

  return (
    <>
      <BrandBar>
        <span className="crumb">/ {dictionary.taskCrumb}</span>
        <LocaleSwitch
          current={view.locale}
          path={`/tasks/${view.id}`}
          locales={view.locales}
          label={dictionary.localeSwitchLabel}
        />
      </BrandBar>

      <Panel>
        <div className="row">
          <Chip>
            {dictionary.samples} · {view.samples.length}
          </Chip>
          <StatusChip view={view} copy={dictionary} />
          <div className="grow" />
          <a className="btn" href={`/${view.locale}/tasks/${view.id}/submit`}>
            {dictionary.openSubmit}
          </a>
        </div>
        <h1 style={{ marginTop: "var(--s-3)" }}>{view.title}</h1>
        <FactsList view={view} copy={dictionary} />
      </Panel>

      <StatementPanel view={view} copy={dictionary} />

      {view.status === "draft" ? (
        <Panel>
          <p className="small muted">{dictionary.draftBanner}</p>
        </Panel>
      ) : null}
      {view.status === "rejected" ? (
        <Panel>
          <p className="small muted">{dictionary.rejectedBanner}</p>
        </Panel>
      ) : null}
    </>
  );
};

export default TaskPage;
