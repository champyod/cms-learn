// Task index — navigation, not the designed home.
//
// It exists because a task view with no way to reach it is a page nobody can use; the path home with
// the stage rail, current module and next task is 003.2c. Every row is read from the bank, including
// the verification state, so a draft is visible as a draft rather than looking student-ready.
import { notFound } from "next/navigation";
import type { Metadata } from "next";
import { LOCALES, isLocale, readBank } from "@/lib/bank";
import { copy, statusLabel } from "@/lib/i18n";
import { BrandBar, Chip, LocaleSwitch, Panel } from "@/components/ui";

export const generateStaticParams = (): { locale: string }[] => LOCALES.map((locale) => ({ locale }));

export const metadata: Metadata = { title: "cms-learn" };

const IndexPage = async ({ params }: { params: Promise<{ locale: string }> }) => {
  const { locale } = await params;
  if (!isLocale(locale)) notFound();
  const dictionary = copy(locale);
  const bank = readBank();

  return (
    <>
      <BrandBar>
        <span className="crumb">/ {dictionary.taskCrumb}</span>
        <LocaleSwitch current={locale} path="" locales={LOCALES} label={dictionary.localeSwitchLabel} />
      </BrandBar>

      <Panel pad={false}>
        <ul className="list">
          {bank.tasks.map((task) => (
            <li key={task.id}>
              <a className="grow" href={`/${locale}/tasks/${task.id}`}>
                {task.title[locale]}
              </a>
              <Chip>{task.difficulty}</Chip>
              <Chip tone={task.status === "published" ? "accent" : "warn"}>{statusLabel(task.status, dictionary)}</Chip>
            </li>
          ))}
        </ul>
      </Panel>
    </>
  );
};

export default IndexPage;
